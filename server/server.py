#!/usr/bin/env python3
"""Shared Dojo + leaderboard server for the TekkenOffline build of Tekken Mobile.

Each phone keeps running its own in-game offline server. That server forwards
only the multiplayer parts here: its defending dojo team, its fighters' AI,
fight results, and leaderboard reads.

Standard library only. Run:  python server.py --port 17500
"""
import argparse
import collections
import datetime
import getpass
import hashlib
import hmac
import html
import json
import math
import os
import random
import re
import secrets
import signal
import sqlite3
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

sys.path.insert(0, os.path.dirname(__file__))
import accounts
import saves
import bracket
import cup_time
import patches
import ranked
import vs_ws

VERSION = 1
RULE_VERSION = 2

# Limits. Public server, so every input is bounded.
MAX_BODY = 1_200_000           # bytes per request (AI blobs are up to 1 MB)
MAX_DOJO_JSON = 256_000        # bytes for one dojo snapshot
MAX_AI_JSON = 1_000_000        # bytes for one fighter AI blob
MAX_DEFENDERS = 5
MAX_FIGHTER_LEVEL = 200        # sanity cap, well above anything legit
MAX_NAME = 24
MAX_AIS_PER_PLAYER = 300
OFFER_TTL_S = 24 * 3600        # an offered opponent can be reported for this long
ACTIVE_WINDOW_S = 30 * 24 * 3600
START_RATING = 1000.0
ELO_K = 32.0
RATE_PER_MIN = 120             # requests per IP per minute
REGISTER_PER_HOUR = 10         # new accounts per IP per hour
SESSION_TTL_S = 90 * 24 * 3600 # 90 days session expiry, renewed on use
REBIND_LOCK_S = 7 * 24 * 3600  # 7 days recovery rebind lock
NEW_ACCOUNTS_PER_DAY = 3
MIN_ROUND_S = 12
FIGHT_EXPIRY_S = 15 * 60       # 15 minutes
MAX_DAILY_FIGHTS = 30
MAX_V2_DAILY_STARTS = MAX_DAILY_FIGHTS
DEFENDER_DAILY_LOSS_CAP = 100.0
IDEMPOTENCY_TTL_S = 24 * 3600  # 24 hours
ADMIN_SESSION_TTL_S = 12 * 3600  # 12 hours
ADMIN_LOCKOUT_TTL_S = 15 * 60   # 15 minutes
ADMIN_LOCKOUT_ATTEMPTS = 5

SEASON_GRACE_S = 15 * 60            # 15 minutes grace window
SEASON_QUALIFY_ATTACKS = 10         # 10 ranked attacks vs 5 distinct opponents
SEASON_QUALIFY_DISTINCT_OPPS = 5
SEASON_PLACEMENT_ATTACKS = 5        # placement K=48 for first 5 attacks
SEASON_PLACEMENT_K = 48.0
SEASON_STANDARD_K = 32.0
SEASON_DEFENDER_LOSS_FACTOR = 0.5   # defender loss 0.5 x attacker gain
SEASON_DEFENDER_DAILY_LOSS_CAP = 60.0 # capped at 60 per UTC day
SEASON_SAME_DEFENDER_DAILY_FULL_GAIN_MAX = 3 # same-defender full gain max 3 per day then 0
SEASON_REWARD_MIN_ACCOUNT_AGE_S = 7 * 86400  # rewards only for accounts >= 7 days old
SEASON_RESET_FACTOR = 0.5


def compute_tier(rating, rank=None, num_qualifiers=None, qualified=True):
    if not qualified:
        return "Unranked"
    if rank is not None and num_qualifiers is not None:
        if num_qualifiers >= 3 and rank <= 3 and rating >= 1450.0:
            return "Champion"
    if rating >= 1450.0:
        return "Diamond"
    elif rating >= 1300.0:
        return "Platinum"
    elif rating >= 1150.0:
        return "Gold"
    elif rating >= 1000.0:
        return "Silver"
    else:
        return "Bronze"


def compute_month_window(t):
    dt = datetime.datetime.fromtimestamp(t, datetime.timezone.utc)
    start_dt = datetime.datetime(dt.year, dt.month, 1, 0, 0, 0, tzinfo=datetime.timezone.utc)
    if dt.month == 12:
        end_dt = datetime.datetime(dt.year + 1, 1, 1, 0, 0, 0, tzinfo=datetime.timezone.utc)
    else:
        end_dt = datetime.datetime(dt.year, dt.month + 1, 1, 0, 0, 0, tzinfo=datetime.timezone.utc)
    return start_dt.timestamp(), end_dt.timestamp(), dt.strftime("%B %Y")

VALID_BAN_REASONS = ("cheating", "win_trading", "abuse", "multi_accounting", "other")
BAN_LENGTHS = {
    "1h": 3600.0,
    "1d": 86400.0,
    "7d": 7 * 86400.0,
    "30d": 30 * 86400.0,
    "permanent": None,
}

VS_FOUGHT_FRAMES = 300


def is_vs_match_fought(host_frames, guest_frames):
    if host_frames is None or guest_frames is None:
        return False
    return host_frames >= VS_FOUGHT_FRAMES and guest_frames >= VS_FOUGHT_FRAMES

ID_RE = re.compile(r"^[A-Za-z0-9_\-]{1,64}$")
DEVICE_RE = re.compile(r"^[0-9a-fA-F]{64}$")
SECRET_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "secret.key")


def hash_admin_password(password, salt=None):
    if salt is None:
        salt = secrets.token_bytes(16)
    elif isinstance(salt, str):
        salt = bytes.fromhex(salt)
    pw_bytes = password.encode("utf-8") if isinstance(password, str) else password
    pw_hash = hashlib.scrypt(pw_bytes, salt=salt, n=2**14, r=8, p=1)
    return pw_hash, salt


def verify_admin_password(password, pw_hash, salt):
    pw_bytes = password.encode("utf-8") if isinstance(password, str) else password
    if isinstance(salt, str):
        try:
            salt = bytes.fromhex(salt)
        except ValueError:
            salt = salt.encode("utf-8")
    if isinstance(pw_hash, str):
        try:
            pw_hash = bytes.fromhex(pw_hash)
        except ValueError:
            pw_hash = pw_hash.encode("utf-8")
    computed = hashlib.scrypt(pw_bytes, salt=salt, n=2**14, r=8, p=1)
    return hmac.compare_digest(computed, pw_hash)


def _restrict_file_permissions(path):
    """Best effort 0600 on POSIX. Windows ignores the mode argument anyway."""
    if not hasattr(os, "chmod"):
        return
    try:
        os.chmod(path, 0o600)
    except OSError:
        pass


def load_or_create_secret(secret_path=None):
    path = secret_path or SECRET_FILE
    if os.path.exists(path):
        _restrict_file_permissions(path)
        with open(path, "rb") as f:
            data = f.read()
        if len(data) == 32:
            return data
        # Never silently replace a key that exists but is unusable: that would
        # invalidate every issued player token, so make the operator decide.
        raise RuntimeError(
            f"secret key file {path!r} contains {len(data)} bytes, expected 32. "
            "Restore the original key, or delete the file to generate a new one "
            "(this logs out every player)."
        )
    secret = secrets.token_bytes(32)
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    try:
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    except FileExistsError:
        # Another process won the race; use its key.
        with open(path, "rb") as f:
            data = f.read()
        if len(data) == 32:
            _restrict_file_permissions(path)
            return data
        raise RuntimeError(f"secret key file {path!r} was created concurrently with a bad length")
    with os.fdopen(fd, "wb") as f:
        f.write(secret)
    _restrict_file_permissions(path)
    return secret


def now():
    return time.time()


SERVER_START_TIME = now()


def format_uptime(seconds):
    s = int(seconds)
    h = s // 3600
    m = (s % 3600) // 60
    sec = s % 60
    return f"{h}h {m}m {sec}s"


LOG_RING_BUFFER = collections.deque(maxlen=500)
LOG_LOCK = threading.Lock()


def sanitize_log_message(msg):
    if not isinstance(msg, str):
        msg = str(msg)
    # Redact Authorization headers or tokens if ever present
    msg = re.sub(r'Bearer\s+[A-Za-z0-9_\-\.]+', 'Bearer [REDACTED]', msg, flags=re.IGNORECASE)
    msg = re.sub(r'token[=:]\s*["\']?[0-9a-fA-F]{32,}["\']?', 'token=[REDACTED]', msg, flags=re.IGNORECASE)
    # Redact raw hex secrets/tokens (32+ hex chars)
    msg = re.sub(r'\b[0-9a-fA-F]{32,}\b', '[REDACTED]', msg)
    return msg


def log_server(level, message):
    lvl = str(level or "info").strip().lower()
    if lvl not in ("info", "warn", "error"):
        lvl = "info"
    clean_msg = sanitize_log_message(message)
    entry = {
        "at": now(),
        "level": lvl,
        "message": clean_msg,
    }
    with LOG_LOCK:
        LOG_RING_BUFFER.append(entry)
    sys.stderr.write(f"[{lvl.upper()}] {clean_msg}\n")
    return entry


class RequestCounters:
    def __init__(self):
        self.lock = threading.Lock()
        self.minute_counts = collections.defaultdict(lambda: {"req": 0, "4xx": 0, "5xx": 0})

    def record(self, status, at=None):
        t = at if at is not None else now()
        m = int(t) // 60
        try:
            status_code = int(status)
        except (ValueError, TypeError):
            status_code = 0
        with self.lock:
            entry = self.minute_counts[m]
            entry["req"] += 1
            if 400 <= status_code < 500:
                entry["4xx"] += 1
            elif 500 <= status_code < 600:
                entry["5xx"] += 1
            cutoff = m - 120
            for old_m in list(self.minute_counts.keys()):
                if old_m < cutoff:
                    del self.minute_counts[old_m]

    def get_last_60_minutes(self, at=None):
        t = at if at is not None else now()
        curr_m = int(t) // 60
        minutes = []
        total_req = 0
        total_4xx = 0
        total_5xx = 0
        with self.lock:
            for m in range(curr_m - 59, curr_m + 1):
                data = self.minute_counts.get(m, {"req": 0, "4xx": 0, "5xx": 0})
                r = data["req"]
                c4 = data["4xx"]
                c5 = data["5xx"]
                total_req += r
                total_4xx += c4
                total_5xx += c5
                minutes.append({
                    "minute": m * 60,
                    "requests": r,
                    "4xx": c4,
                    "5xx": c5,
                })
        return {
            "minutes": minutes,
            "total_requests": total_req,
            "total_4xx": total_4xx,
            "total_5xx": total_5xx,
            "req_per_min": round(total_req / 60.0, 2),
        }


def generate_inline_svg(points, color="#2ed573", label="", width=460, height=130, zero_baseline=True):
    if not points:
        return f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" class="chart-svg"></svg>'

    pad_left = 45 if not zero_baseline else 35
    pad_right = 15
    pad_top = 15
    pad_bottom = 25
    plot_w = width - pad_left - pad_right
    plot_h = height - pad_top - pad_bottom

    vals = [p.get("value", 0) for p in points]
    max_val = max(vals) if vals else 0
    min_val = min(vals) if vals else 0
    if zero_baseline:
        scale_min = 0
        scale_max = max_val if max_val > 0 else 1
    else:
        scale_min = max(0, int(math.floor(min_val / 25.0) * 25) - 25)
        scale_max = int(math.ceil(max_val / 25.0) * 25) + 25
        if scale_max <= scale_min:
            scale_max = scale_min + 50

    val_range = scale_max - scale_min
    if val_range <= 0:
        val_range = 1

    n = len(points)
    coords = []
    for i, p in enumerate(points):
        x = pad_left + (i * plot_w / (n - 1) if n > 1 else plot_w / 2)
        v = p.get("value", 0)
        y = pad_top + plot_h - ((v - scale_min) / val_range) * plot_h
        coords.append((x, y, p.get("day", ""), v))

    polyline_pts = " ".join(f"{x:.1f},{y:.1f}" for x, y, _, _ in coords)
    first_x = coords[0][0]
    last_x = coords[-1][0]
    base_y = pad_top + plot_h
    area_pts = f"{first_x:.1f},{base_y:.1f} {polyline_pts} {last_x:.1f},{base_y:.1f}"

    mid_y = pad_top + plot_h / 2
    mid_val = int(round(scale_min + val_range / 2))
    svg_parts = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" class="chart-svg" style="width:100%;height:auto;display:block;">',
        f'<line x1="{pad_left}" y1="{pad_top}" x2="{width - pad_right}" y2="{pad_top}" stroke="#2a3040" stroke-width="1" stroke-dasharray="3,3" />',
        f'<line x1="{pad_left}" y1="{mid_y:.1f}" x2="{width - pad_right}" y2="{mid_y:.1f}" stroke="#2a3040" stroke-width="1" stroke-dasharray="3,3" />',
        f'<line x1="{pad_left}" y1="{base_y}" x2="{width - pad_right}" y2="{base_y}" stroke="#2a3040" stroke-width="1" />',
        f'<text x="{pad_left - 5}" y="{pad_top + 4}" fill="#8c9ba5" font-size="10" text-anchor="end">{scale_max}</text>',
        f'<text x="{pad_left - 5}" y="{mid_y + 3:.1f}" fill="#8c9ba5" font-size="10" text-anchor="end">{mid_val}</text>',
        f'<text x="{pad_left - 5}" y="{base_y + 3}" fill="#8c9ba5" font-size="10" text-anchor="end">{scale_min}</text>',
        f'<polygon fill="{color}" fill-opacity="0.15" points="{area_pts}" />',
        f'<polyline fill="none" stroke="{color}" stroke-width="2" points="{polyline_pts}" />',
    ]

    for x, y, day, val in coords:
        svg_parts.append(
            f'<circle cx="{x:.1f}" cy="{y:.1f}" r="2.5" fill="{color}"><title>{day}: {val}</title></circle>'
        )

    if coords:
        start_day = coords[0][2]
        end_day = coords[-1][2]
        s_lbl = start_day[5:] if len(start_day) >= 10 else start_day
        e_lbl = end_day[5:] if len(end_day) >= 10 else end_day
        svg_parts.append(
            f'<text x="{pad_left}" y="{height - 5}" fill="#8c9ba5" font-size="10" text-anchor="start">{s_lbl}</text>'
        )
        svg_parts.append(
            f'<text x="{width - pad_right}" y="{height - 5}" fill="#8c9ba5" font-size="10" text-anchor="end">{e_lbl}</text>'
        )

    svg_parts.append('</svg>')
    return "".join(svg_parts)


def clean_name(s):
    s = "".join(ch for ch in str(s or "") if ch.isprintable())
    return s.strip()[:MAX_NAME] or "Fighter"


def fighter_max_hp(f):
    if not isinstance(f, dict):
        return 0
    ci = f.get("characterInfo") or {}
    hp = (ci.get("cachedInfo") or {}).get("maxHp")
    if hp is None:
        hp = (ci.get("health") or {}).get("hp", 0)
    try:
        return max(0, int(hp))
    except (ValueError, TypeError):
        return 0


def team_total_hp(dojo):
    if not isinstance(dojo, dict):
        return 0
    fighters = dojo.get("fighters") or []
    total = 0
    for f in fighters:
        if not isinstance(f, dict):
            continue
        ci = f.get("characterInfo") or {}
        cached = ci.get("cachedInfo") or {}
        hp = cached.get("maxHp")
        if hp is None:
            hp = (ci.get("health") or {}).get("hp", 0)
        try:
            total += int(hp)
        except (ValueError, TypeError):
            pass
    return total


class ApiError(Exception):
    def __init__(self, status, message, keep=False, extra=None):
        super().__init__(message)
        self.status = status
        self.message = message
        self.keep = keep
        self.extra = extra or {}


class SweepResult(int):
    def __new__(cls, val, ids=None):
        obj = super().__new__(cls, val)
        obj.ids = ids or []
        return obj


class Store:
    def __init__(self, path, secret=None, secret_path=None, patch_base=None, patches_dir=None):
        self.lock = threading.Lock()
        self.db_path = os.path.abspath(path) if path != ":memory:" else path
        self.start_time = now()
        self.backups_dir = None
        self.season_duration = None
        self.request_counters = RequestCounters()
        self.last_closed_vs_matches = []
        self.hub = None
        sec = secret or secret_path
        if isinstance(sec, bytes) and len(sec) == 32:
            self.secret = sec
        elif isinstance(sec, str):
            self.secret = load_or_create_secret(sec)
        else:
            self.secret = load_or_create_secret()
        if path != ":memory:":
            db_dir = os.path.dirname(self.db_path)
            if db_dir:
                os.makedirs(db_dir, exist_ok=True)
        self.db = sqlite3.connect(path, check_same_thread=False)
        if path != ":memory:":
            _restrict_file_permissions(self.db_path)
        self.db.row_factory = sqlite3.Row
        self.db.executescript(
            """
            PRAGMA journal_mode=WAL;
            CREATE TABLE IF NOT EXISTS players (
                id TEXT PRIMARY KEY,
                token TEXT NOT NULL,
                name TEXT NOT NULL,
                created REAL NOT NULL,
                last_seen REAL NOT NULL,
                rating REAL NOT NULL DEFAULT 1000,
                atk_fights INTEGER NOT NULL DEFAULT 0,
                atk_wins INTEGER NOT NULL DEFAULT 0,
                atk_damage INTEGER NOT NULL DEFAULT 0,
                def_fights INTEGER NOT NULL DEFAULT 0,
                def_wins INTEGER NOT NULL DEFAULT 0,
                def_damage_taken INTEGER NOT NULL DEFAULT 0,
                power INTEGER NOT NULL DEFAULT 0,
                best_fighter TEXT NOT NULL DEFAULT '',
                dojo TEXT,
                dojo_updated REAL,
                banned INTEGER NOT NULL DEFAULT 0,
                last_away_check REAL NOT NULL DEFAULT 0
            );
            CREATE TABLE IF NOT EXISTS ai (
                owner TEXT NOT NULL,
                fighter TEXT NOT NULL,
                blob TEXT NOT NULL,
                updated REAL NOT NULL,
                PRIMARY KEY (owner, fighter)
            );
            CREATE TABLE IF NOT EXISTS offers (
                attacker TEXT NOT NULL,
                defender TEXT NOT NULL,
                expires REAL NOT NULL,
                rounds_left INTEGER NOT NULL,
                fight_id INTEGER,
                PRIMARY KEY (attacker, defender)
            );
            CREATE TABLE IF NOT EXISTS ip_events (
                ip TEXT NOT NULL,
                kind TEXT NOT NULL,
                at REAL NOT NULL
            );
            CREATE INDEX IF NOT EXISTS ip_events_idx ON ip_events (ip, kind, at);
            CREATE TABLE IF NOT EXISTS fights (
                id INTEGER PRIMARY KEY,
                mode TEXT DEFAULT 'dojo',
                attacker TEXT,
                defender TEXT,
                started REAL,
                ended REAL,
                winner TEXT,
                rounds_a INTEGER,
                rounds_d INTEGER,
                rated INTEGER,
                status TEXT DEFAULT 'ok',
                attacker_name TEXT,
                defender_name TEXT,
                defender_team TEXT,
                snapshot_hash TEXT,
                damage INTEGER,
                duration_s REAL,
                flags TEXT,
                closed INTEGER DEFAULT 0,
                attacker_team TEXT
            );
            CREATE INDEX IF NOT EXISTS fights_attacker_ended_idx ON fights (attacker, ended);
            CREATE INDEX IF NOT EXISTS fights_defender_ended_idx ON fights (defender, ended);
            CREATE TABLE IF NOT EXISTS fight_rounds (
                fight_id INTEGER,
                round_no INTEGER,
                winner TEXT,
                damage INTEGER,
                created REAL,
                PRIMARY KEY (fight_id, round_no)
            );
            CREATE TABLE IF NOT EXISTS rating_events (
                id INTEGER PRIMARY KEY,
                player TEXT,
                fight_id INTEGER,
                before REAL,
                after REAL,
                expected REAL,
                k REAL,
                reason_codes TEXT,
                rule_version INTEGER,
                created REAL
            );
            CREATE INDEX IF NOT EXISTS rating_events_player_created_idx ON rating_events (player, created);
            CREATE TABLE IF NOT EXISTS accounts (
                id TEXT PRIMARY KEY,
                player_no INTEGER UNIQUE NOT NULL,
                name TEXT NOT NULL,
                created REAL NOT NULL,
                last_seen REAL NOT NULL,
                status TEXT NOT NULL DEFAULT 'ok',
                recovery_hash TEXT,
                last_recovered REAL,
                rating REAL NOT NULL DEFAULT 1000,
                atk_fights INTEGER NOT NULL DEFAULT 0,
                atk_wins INTEGER NOT NULL DEFAULT 0,
                atk_damage INTEGER NOT NULL DEFAULT 0,
                def_fights INTEGER NOT NULL DEFAULT 0,
                def_wins INTEGER NOT NULL DEFAULT 0,
                def_damage_taken INTEGER NOT NULL DEFAULT 0,
                power INTEGER NOT NULL DEFAULT 0,
                best_fighter TEXT NOT NULL DEFAULT '',
                dojo TEXT,
                dojo_updated REAL,
                vs_rating REAL NOT NULL DEFAULT 1000,
                vs_wins INTEGER NOT NULL DEFAULT 0,
                vs_losses INTEGER NOT NULL DEFAULT 0,
                vs_quits INTEGER NOT NULL DEFAULT 0
            );
            CREATE TABLE IF NOT EXISTS devices (
                device_hash TEXT PRIMARY KEY,
                account_id TEXT NOT NULL,
                first_seen REAL NOT NULL,
                last_seen REAL NOT NULL,
                bound_at REAL NOT NULL DEFAULT 0,
                attested INTEGER NOT NULL DEFAULT 0
            );
            CREATE INDEX IF NOT EXISTS devices_account_idx ON devices (account_id);
            CREATE TABLE IF NOT EXISTS sessions (
                token_hash TEXT PRIMARY KEY,
                account_id TEXT NOT NULL,
                device_hash TEXT NOT NULL,
                created REAL NOT NULL,
                expires REAL NOT NULL
            );
            CREATE INDEX IF NOT EXISTS sessions_account_idx ON sessions (account_id);
            CREATE INDEX IF NOT EXISTS sessions_device_idx ON sessions (device_hash);
            CREATE TABLE IF NOT EXISTS flags (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                account_id TEXT NOT NULL,
                kind TEXT NOT NULL,
                detail TEXT,
                at REAL NOT NULL,
                reviewed INTEGER DEFAULT 0
            );
            CREATE INDEX IF NOT EXISTS flags_account_idx ON flags (account_id);
            CREATE TABLE IF NOT EXISTS idempotency (
                account_id TEXT NOT NULL,
                key TEXT NOT NULL,
                response TEXT NOT NULL,
                at REAL NOT NULL,
                PRIMARY KEY (account_id, key)
            );
            CREATE INDEX IF NOT EXISTS idempotency_at_idx ON idempotency (at);
            CREATE TABLE IF NOT EXISTS admin_log (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                at REAL NOT NULL,
                admin TEXT NOT NULL,
                action TEXT NOT NULL,
                target TEXT NOT NULL,
                detail TEXT
            );
            CREATE INDEX IF NOT EXISTS admin_log_at_idx ON admin_log (at);
            CREATE INDEX IF NOT EXISTS admin_log_target_idx ON admin_log (target);
            CREATE TABLE IF NOT EXISTS stats_daily (
                day TEXT PRIMARY KEY,
                active_players INTEGER NOT NULL DEFAULT 0,
                fights INTEGER NOT NULL DEFAULT 0
            );
            CREATE INDEX IF NOT EXISTS stats_daily_day_idx ON stats_daily (day);
            CREATE TABLE IF NOT EXISTS name_history (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                account_id TEXT NOT NULL,
                name TEXT NOT NULL,
                at REAL NOT NULL
            );
            CREATE INDEX IF NOT EXISTS name_history_account_idx ON name_history (account_id, at);
            CREATE TABLE IF NOT EXISTS admin_notes (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                account_id TEXT NOT NULL,
                at REAL NOT NULL,
                text TEXT NOT NULL
            );
            CREATE INDEX IF NOT EXISTS admin_notes_account_idx ON admin_notes (account_id, at);
            CREATE TABLE IF NOT EXISTS bans (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                account_id TEXT NOT NULL,
                reason_code TEXT NOT NULL,
                reason_text TEXT,
                starts REAL NOT NULL,
                ends REAL,
                created_by TEXT NOT NULL,
                lifted_at REAL,
                lifted_reason TEXT
            );
            CREATE INDEX IF NOT EXISTS bans_account_idx ON bans (account_id);
            CREATE INDEX IF NOT EXISTS bans_ends_idx ON bans (ends);
            CREATE TABLE IF NOT EXISTS banned_devices (
                device_hash TEXT PRIMARY KEY,
                account_id TEXT NOT NULL,
                created REAL NOT NULL
            );
            CREATE INDEX IF NOT EXISTS banned_devices_account_idx ON banned_devices (account_id);
            CREATE TABLE IF NOT EXISTS settings (
                key TEXT PRIMARY KEY,
                value TEXT
            );
            CREATE TABLE IF NOT EXISTS messages (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                kind TEXT NOT NULL,
                title TEXT NOT NULL,
                body TEXT NOT NULL DEFAULT '',
                link_url TEXT,
                link_label TEXT NOT NULL DEFAULT 'Open link',
                min_build INTEGER,
                max_build INTEGER,
                starts_at REAL,
                ends_at REAL,
                active INTEGER NOT NULL DEFAULT 1,
                created_at REAL NOT NULL,
                created_by TEXT NOT NULL DEFAULT 'local'
            );
            CREATE INDEX IF NOT EXISTS messages_active_idx ON messages (active, starts_at, ends_at);
            CREATE TABLE IF NOT EXISTS admins (
                name TEXT PRIMARY KEY,
                pw_hash BLOB NOT NULL,
                salt BLOB NOT NULL,
                created REAL NOT NULL,
                last_login REAL,
                failed_count INTEGER NOT NULL DEFAULT 0,
                locked_until REAL
            );
            CREATE TABLE IF NOT EXISTS admin_sessions (
                token_hash TEXT PRIMARY KEY,
                admin TEXT NOT NULL,
                created REAL NOT NULL,
                expires REAL NOT NULL
            );
            CREATE INDEX IF NOT EXISTS admin_sessions_admin_idx ON admin_sessions (admin);
            CREATE INDEX IF NOT EXISTS admin_sessions_expires_idx ON admin_sessions (expires);
            CREATE TABLE IF NOT EXISTS page_tokens (
                token_hash TEXT PRIMARY KEY,
                account_id TEXT NOT NULL,
                created REAL NOT NULL,
                expires REAL NOT NULL
            );
            CREATE INDEX IF NOT EXISTS page_tokens_expires_idx ON page_tokens (expires);
            CREATE INDEX IF NOT EXISTS page_tokens_account_idx ON page_tokens (account_id);
            CREATE TABLE IF NOT EXISTS seasons (
                id INTEGER PRIMARY KEY,
                name TEXT NOT NULL,
                starts_at REAL NOT NULL,
                ends_at REAL NOT NULL,
                state TEXT NOT NULL DEFAULT 'upcoming',
                reset_factor REAL NOT NULL DEFAULT 0.5
            );
            CREATE INDEX IF NOT EXISTS seasons_state_idx ON seasons (state);
            CREATE TABLE IF NOT EXISTS season_ratings (
                season_id INTEGER NOT NULL,
                player_no INTEGER NOT NULL,
                account_id TEXT NOT NULL,
                track TEXT NOT NULL DEFAULT 'dojo',
                rating REAL NOT NULL DEFAULT 1000.0,
                peak REAL NOT NULL DEFAULT 1000.0,
                attacks INTEGER NOT NULL DEFAULT 0,
                wins INTEGER NOT NULL DEFAULT 0,
                distinct_opps INTEGER NOT NULL DEFAULT 0,
                placement_left INTEGER NOT NULL DEFAULT 5,
                PRIMARY KEY (season_id, player_no, track)
            );
            CREATE INDEX IF NOT EXISTS season_ratings_account_idx ON season_ratings (season_id, account_id, track);
            CREATE INDEX IF NOT EXISTS season_ratings_rating_idx ON season_ratings (season_id, track, rating);
            CREATE TABLE IF NOT EXISTS season_results (
                season_id INTEGER NOT NULL,
                player_no INTEGER NOT NULL,
                account_id TEXT NOT NULL,
                track TEXT NOT NULL DEFAULT 'dojo',
                final_rating REAL NOT NULL,
                rank INTEGER NOT NULL,
                tier TEXT NOT NULL,
                granted_at REAL NOT NULL,
                held INTEGER DEFAULT 0,
                PRIMARY KEY (season_id, player_no, track)
            );
            CREATE INDEX IF NOT EXISTS season_results_season_rank_idx ON season_results (season_id, track, rank);
            CREATE TABLE IF NOT EXISTS badges (
                player_no INTEGER NOT NULL,
                badge_id TEXT NOT NULL,
                season_id INTEGER NOT NULL,
                shown INTEGER NOT NULL DEFAULT 1,
                account_id TEXT NOT NULL,
                PRIMARY KEY (season_id, player_no)
            );
            CREATE INDEX IF NOT EXISTS badges_player_shown_idx ON badges (player_no, shown);
            CREATE TABLE IF NOT EXISTS season_holds (
                season_id INTEGER NOT NULL,
                player_no INTEGER NOT NULL,
                held_at REAL NOT NULL,
                PRIMARY KEY (season_id, player_no)
            );
            CREATE TABLE IF NOT EXISTS season_reports (
                season_id INTEGER PRIMARY KEY,
                created REAL NOT NULL,
                report_json TEXT NOT NULL
            );
            CREATE TABLE IF NOT EXISTS cup_templates (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                name TEXT NOT NULL,
                kind TEXT NOT NULL DEFAULT 'dojo',
                ruleset TEXT NOT NULL DEFAULT '{}',
                weekday_draw INTEGER NOT NULL DEFAULT 4,
                time_draw TEXT NOT NULL DEFAULT '18:00',
                round_hours REAL NOT NULL DEFAULT 12.0,
                size_cap INTEGER NOT NULL DEFAULT 64,
                active INTEGER NOT NULL DEFAULT 1
            );
            CREATE TABLE IF NOT EXISTS cups (
                id TEXT PRIMARY KEY,
                template_id INTEGER,
                name TEXT NOT NULL,
                kind TEXT NOT NULL DEFAULT 'dojo',
                ruleset TEXT NOT NULL DEFAULT '{}',
                status TEXT NOT NULL DEFAULT 'scheduled',
                entry_close REAL NOT NULL,
                starts REAL NOT NULL,
                ends REAL NOT NULL,
                size INTEGER NOT NULL DEFAULT 0,
                discord_msg TEXT,
                created_at REAL NOT NULL
            );
            CREATE INDEX IF NOT EXISTS cups_status_idx ON cups (status);
            CREATE INDEX IF NOT EXISTS cups_starts_idx ON cups (starts);

            CREATE TABLE IF NOT EXISTS cup_entries (
                cup_id TEXT NOT NULL,
                account_id TEXT NOT NULL,
                seed INTEGER NOT NULL DEFAULT 0,
                team TEXT NOT NULL DEFAULT '{}',
                team_hash TEXT NOT NULL DEFAULT '',
                ai_ref TEXT,
                opted_out INTEGER NOT NULL DEFAULT 0,
                result TEXT,
                PRIMARY KEY (cup_id, account_id)
            );
            CREATE INDEX IF NOT EXISTS cup_entries_acc_idx ON cup_entries (account_id);
            CREATE INDEX IF NOT EXISTS cup_entries_cup_seed_idx ON cup_entries (cup_id, seed);

            CREATE TABLE IF NOT EXISTS cup_matches (
                id TEXT PRIMARY KEY,
                cup_id TEXT NOT NULL,
                round INTEGER NOT NULL,
                slot INTEGER NOT NULL,
                a TEXT,
                b TEXT,
                winner TEXT,
                status TEXT NOT NULL DEFAULT 'pending',
                opens REAL,
                deadline REAL,
                next_match TEXT,
                next_side TEXT,
                a_seed INTEGER,
                b_seed INTEGER
            );
            CREATE INDEX IF NOT EXISTS cup_matches_cup_round_idx ON cup_matches (cup_id, round, status);
            CREATE INDEX IF NOT EXISTS cup_matches_a_idx ON cup_matches (cup_id, a);
            CREATE INDEX IF NOT EXISTS cup_matches_b_idx ON cup_matches (cup_id, b);

            CREATE TABLE IF NOT EXISTS cup_games (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                match_id TEXT NOT NULL,
                attacker TEXT NOT NULL,
                fight_id INTEGER,
                vs_match_id TEXT,
                kos INTEGER NOT NULL DEFAULT 0,
                hp_pct REAL NOT NULL DEFAULT 0.0,
                seconds REAL NOT NULL DEFAULT 0.0,
                at REAL NOT NULL
            );
            CREATE INDEX IF NOT EXISTS cup_games_match_idx ON cup_games (match_id, attacker);

            CREATE TABLE IF NOT EXISTS cup_optout (
                account_id TEXT PRIMARY KEY,
                until REAL NOT NULL
            );

            CREATE TABLE IF NOT EXISTS vs_matches (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                host_no INTEGER,
                guest_no INTEGER,
                room INTEGER NOT NULL,
                started_at REAL NOT NULL,
                ended_at REAL,
                status TEXT NOT NULL DEFAULT 'live',
                winner_no INTEGER,
                host_report TEXT,
                guest_report TEXT,
                dropped_no INTEGER,
                host_rating_before REAL,
                host_rating_after REAL,
                guest_rating_before REAL,
                guest_rating_after REAL,
                host_frames INTEGER,
                guest_frames INTEGER
            );
            CREATE INDEX IF NOT EXISTS vs_matches_status_started_idx ON vs_matches (status, started_at);
            CREATE INDEX IF NOT EXISTS vs_matches_host_idx ON vs_matches (host_no);
            CREATE INDEX IF NOT EXISTS vs_matches_guest_idx ON vs_matches (guest_no);

            CREATE TABLE IF NOT EXISTS vs_rating_events (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                match_id INTEGER,
                player_no INTEGER NOT NULL,
                before REAL NOT NULL,
                after REAL NOT NULL,
                created REAL NOT NULL
            );
            CREATE INDEX IF NOT EXISTS vs_rating_events_player_idx ON vs_rating_events (player_no, created);
            """
        )
        accounts.ensure_schema(self.db)
        saves.ensure_schema(self.db)
        cols = [r["name"] for r in self.db.execute("PRAGMA table_info(offers)").fetchall()]
        if "fight_id" not in cols:
            self.db.execute("ALTER TABLE offers ADD COLUMN fight_id INTEGER")
        cols_acc = [r["name"] for r in self.db.execute("PRAGMA table_info(accounts)").fetchall()]
        if "last_recovered" not in cols_acc:
            self.db.execute("ALTER TABLE accounts ADD COLUMN last_recovered REAL")
        if "last_away_check" not in cols_acc:
            self.db.execute("ALTER TABLE accounts ADD COLUMN last_away_check REAL NOT NULL DEFAULT 0")
        if "title" not in cols_acc:
            self.db.execute("ALTER TABLE accounts ADD COLUMN title TEXT")
        if "vs_rating" not in cols_acc:
            self.db.execute("ALTER TABLE accounts ADD COLUMN vs_rating REAL NOT NULL DEFAULT 1000")
        if "vs_wins" not in cols_acc:
            self.db.execute("ALTER TABLE accounts ADD COLUMN vs_wins INTEGER NOT NULL DEFAULT 0")
        if "vs_losses" not in cols_acc:
            self.db.execute("ALTER TABLE accounts ADD COLUMN vs_losses INTEGER NOT NULL DEFAULT 0")
        if "vs_quits" not in cols_acc:
            self.db.execute("ALTER TABLE accounts ADD COLUMN vs_quits INTEGER NOT NULL DEFAULT 0")
        cols_vs = {r["name"] for r in self.db.execute("PRAGMA table_info(vs_matches)").fetchall()}
        if "host_frames" not in cols_vs:
            self.db.execute("ALTER TABLE vs_matches ADD COLUMN host_frames INTEGER")
        if "guest_frames" not in cols_vs:
            self.db.execute("ALTER TABLE vs_matches ADD COLUMN guest_frames INTEGER")
        cols_fights = {r["name"] for r in self.db.execute("PRAGMA table_info(fights)").fetchall()}
        if "snapshot_hash" not in cols_fights:
            self.db.execute("ALTER TABLE fights ADD COLUMN snapshot_hash TEXT")
        if "damage" not in cols_fights:
            self.db.execute("ALTER TABLE fights ADD COLUMN damage INTEGER")
        if "duration_s" not in cols_fights:
            self.db.execute("ALTER TABLE fights ADD COLUMN duration_s REAL")
        if "flags" not in cols_fights:
            self.db.execute("ALTER TABLE fights ADD COLUMN flags TEXT")
        if "closed" not in cols_fights:
            self.db.execute("ALTER TABLE fights ADD COLUMN closed INTEGER DEFAULT 0")
        if "attacker_team" not in cols_fights:
            self.db.execute("ALTER TABLE fights ADD COLUMN attacker_team TEXT")
        if "season_id" not in cols_fights:
            self.db.execute("ALTER TABLE fights ADD COLUMN season_id INTEGER")
        if "season_delta_a" not in cols_fights:
            self.db.execute("ALTER TABLE fights ADD COLUMN season_delta_a REAL")
        if "season_delta_d" not in cols_fights:
            self.db.execute("ALTER TABLE fights ADD COLUMN season_delta_d REAL")
        if "cup_game" not in cols_fights:
            self.db.execute("ALTER TABLE fights ADD COLUMN cup_game TEXT")
        cols_results = {r["name"] for r in self.db.execute("PRAGMA table_info(season_results)").fetchall()}
        if "held" not in cols_results:
            self.db.execute("ALTER TABLE season_results ADD COLUMN held INTEGER DEFAULT 0")
        cols_badges = {r["name"] for r in self.db.execute("PRAGMA table_info(badges)").fetchall()}
        if "cup_id" not in cols_badges:
            self.db.execute("ALTER TABLE badges ADD COLUMN cup_id TEXT")

        tpl_count = self.db.execute("SELECT COUNT(*) FROM cup_templates").fetchone()[0]
        if tpl_count == 0:
            self.db.execute(
                "INSERT INTO cup_templates (name, kind, ruleset, weekday_draw, time_draw, round_hours, size_cap, active) "
                "VALUES ('Weekly Dojo Cup', 'dojo', '{}', 4, '18:00', 12.0, 64, 1)"
            )
        self.db.execute(
            """
            UPDATE accounts
            SET dojo = (SELECT dojo FROM players WHERE players.id = accounts.id),
                dojo_updated = (SELECT dojo_updated FROM players WHERE players.id = accounts.id)
            WHERE dojo IS NULL AND id IN (SELECT id FROM players WHERE dojo IS NOT NULL)
            """
        )
        self.db.execute(
            """
            INSERT INTO rating_events (player, fight_id, before, after, expected, k, reason_codes, rule_version, created)
            SELECT id, NULL, 0.0, rating, NULL, NULL, ?, ?, created
            FROM players
            WHERE id NOT IN (SELECT DISTINCT player FROM rating_events)
            """,
            (json.dumps(["baseline"]), RULE_VERSION),
        )
        # Migrate existing players to accounts
        unmigrated = self.db.execute(
            "SELECT * FROM players WHERE id NOT IN (SELECT id FROM accounts) ORDER BY created ASC, id ASC"
        ).fetchall()
        if unmigrated:
            max_row = self.db.execute("SELECT MAX(player_no) FROM accounts").fetchone()
            next_no = (max_row[0] or 0) + 1 if max_row and max_row[0] is not None else 1
            for p in unmigrated:
                status = "banned" if p["banned"] else "ok"
                self.db.execute(
                    """
                    INSERT INTO accounts (
                        id, player_no, name, created, last_seen, status, recovery_hash,
                        last_recovered, rating, atk_fights, atk_wins, atk_damage, def_fights,
                        def_wins, def_damage_taken, power, best_fighter, dojo, dojo_updated
                    ) VALUES (?, ?, ?, ?, ?, ?, NULL, NULL, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                    """,
                    (
                        p["id"], next_no, p["name"], p["created"], p["last_seen"], status,
                        p["rating"], p["atk_fights"], p["atk_wins"], p["atk_damage"],
                        p["def_fights"], p["def_wins"], p["def_damage_taken"],
                        p["power"], p["best_fighter"], p["dojo"], p["dojo_updated"],
                    ),
                )
                next_no += 1
        self.db.execute(
            """
            INSERT OR IGNORE INTO banned_devices (device_hash, account_id, created)
            SELECT d.device_hash, d.account_id, ?
            FROM devices d
            JOIN accounts a ON d.account_id = a.id
            WHERE a.status = 'banned'
            """,
            (now(),),
        )
        self.patches = patches.PatchManager(self, patch_base=patch_base, patches_dir=patches_dir)
        self.db.commit()

    # ---- patches -------------------------------------------------------
    def patch_publish(self, body, admin="local"):
        return self.patches.publish(body, admin=admin)

    def patch_activate(self, version_id, admin="local"):
        return self.patches.activate(version_id, admin=admin)

    def patch_disable(self, admin="local"):
        return self.patches.disable(admin=admin)

    def get_patch_manifest(self, raw_build=None):
        return self.patches.get_manifest(raw_build=raw_build)

    def get_patches_list(self):
        return self.patches.get_patches_list()

    def get_patch_table(self, name, source="base"):
        return self.patches.get_table(name, source=source)

    def is_patch_file_allowed(self, version_id, name):
        return self.patches.is_file_download_allowed(version_id, name)

    # ---- helpers -------------------------------------------------------
    def q(self, sql, args=()):
        return self.db.execute(sql, args)

    def close(self):
        """Flush the WAL and close the database, used on a clean shutdown."""
        try:
            self.db.execute("PRAGMA wal_checkpoint(TRUNCATE)")
        except Exception:
            pass
        try:
            self.db.close()
        except Exception:
            pass

    def _resolve_account_id(self, arg):
        if not arg:
            return None
        s = str(arg).strip()
        if s.startswith("#") and s[1:].isdigit():
            acc = self.q("SELECT id FROM accounts WHERE player_no=?", (int(s[1:]),)).fetchone()
            if acc:
                return acc["id"]
        elif s.isdigit():
            acc = self.q("SELECT id FROM accounts WHERE player_no=?", (int(s),)).fetchone()
            if acc:
                return acc["id"]
            acc = self.q("SELECT id FROM accounts WHERE id=?", (s,)).fetchone()
            if acc:
                return acc["id"]
        acc = self.q("SELECT id FROM accounts WHERE id=?", (s,)).fetchone()
        if acc:
            return acc["id"]
        p = self.q("SELECT id FROM players WHERE id=?", (s,)).fetchone()
        if p:
            return p["id"]
        return None

    def _check_ban_expiry(self, account_id):
        if not account_id:
            return
        t = now()
        expired = self.q(
            "SELECT id FROM bans WHERE account_id=? AND lifted_at IS NULL AND ends IS NOT NULL AND ends <= ?",
            (account_id, t),
        ).fetchall()
        if expired:
            for b in expired:
                self.q(
                    "UPDATE bans SET lifted_at=?, lifted_reason='expired' WHERE id=?",
                    (t, b["id"]),
                )
            active = self.q(
                "SELECT 1 FROM bans WHERE account_id=? AND lifted_at IS NULL AND (ends IS NULL OR ends > ?)",
                (account_id, t),
            ).fetchone()
            if not active:
                self.q("UPDATE accounts SET status='ok' WHERE id=? AND status='banned'", (account_id,))
                self.q("UPDATE players SET banned=0 WHERE id=?", (account_id,))
                self.q("DELETE FROM banned_devices WHERE account_id=?", (account_id,))

    def auth(self, body):
        pid = str(body.get("playerId", ""))
        tok = str(body.get("token", ""))
        if not ID_RE.match(pid):
            raise ApiError(400, "bad playerId")
        row = self.q("SELECT * FROM players WHERE id=?", (pid,)).fetchone()
        if row is None or not secrets.compare_digest(row["token"], tok):
            raise ApiError(401, "unknown player or wrong token")
        self._check_ban_expiry(pid)
        row = self.q("SELECT * FROM players WHERE id=?", (pid,)).fetchone()
        if row["banned"]:
            raise ApiError(403, "banned")
        self.q("UPDATE players SET last_seen=? WHERE id=?", (now(), pid))
        return row

    def auth_bearer(self, header, allow_page_token=False):
        if not header or not isinstance(header, str):
            raise ApiError(401, "missing authorization header")
        parts = header.strip().split()
        if len(parts) != 2 or parts[0].lower() != "bearer":
            raise ApiError(401, "invalid authorization header")
        return self.auth_token(parts[1], allow_page_token=allow_page_token)

    def auth_token(self, token, allow_page_token=False):
        if not token or not isinstance(token, str):
            raise ApiError(401, "invalid token")
        tok_hash = hashlib.sha256(token.encode("utf-8")).hexdigest()
        t = now()
        sess = self.q("SELECT * FROM sessions WHERE token_hash=?", (tok_hash,)).fetchone()
        if sess is None:
            if allow_page_token:
                pt = self.q("SELECT * FROM page_tokens WHERE token_hash=?", (tok_hash,)).fetchone()
                if pt is not None:
                    if pt["expires"] < t:
                        self.q("DELETE FROM page_tokens WHERE token_hash=?", (tok_hash,))
                        raise ApiError(401, "invalid or expired token")
                    self._check_ban_expiry(pt["account_id"])
                    acc = self.q("SELECT * FROM accounts WHERE id=?", (pt["account_id"],)).fetchone()
                    if acc is None:
                        raise ApiError(401, "account not found")
                    if acc["status"] == "banned":
                        raise ApiError(403, "banned")
                    return acc
            raise ApiError(401, "invalid or expired token")
        if sess["expires"] < t:
            self.q("DELETE FROM sessions WHERE token_hash=?", (tok_hash,))
            raise ApiError(401, "invalid or expired token")
        self._check_ban_expiry(sess["account_id"])
        acc = self.q("SELECT * FROM accounts WHERE id=?", (sess["account_id"],)).fetchone()
        if acc is None:
            raise ApiError(401, "account not found")
        if acc["status"] == "banned":
            raise ApiError(403, "banned")
        # session expiry renewed on use
        self.q("UPDATE sessions SET expires=? WHERE token_hash=?", (t + SESSION_TTL_S, tok_hash))
        self.q("UPDATE accounts SET last_seen=? WHERE id=?", (t, acc["id"]))
        self.q("UPDATE devices SET last_seen=? WHERE device_hash=?", (t, sess["device_hash"]))
        return acc

    def auth_v2(self, auth, allow_page_token=False):
        if isinstance(auth, dict):
            auth = auth.get("Authorization") or auth.get("authorization", "")
        if not auth or not isinstance(auth, str):
            raise ApiError(401, "missing authorization header")
        return self.auth_bearer(auth, allow_page_token=allow_page_token)

    def auth_history(self, auth):
        return self.auth_v2(auth, allow_page_token=True)

    def auth_page_token(self, token):
        if not token or not isinstance(token, str):
            return None
        tok_hash = hashlib.sha256(token.encode("utf-8")).hexdigest()
        t = now()
        pt = self.q("SELECT * FROM page_tokens WHERE token_hash=?", (tok_hash,)).fetchone()
        if pt is None:
            return None
        if pt["expires"] < t:
            self.q("DELETE FROM page_tokens WHERE token_hash=?", (tok_hash,))
            return None
        self._check_ban_expiry(pt["account_id"])
        acc = self.q("SELECT * FROM accounts WHERE id=?", (pt["account_id"],)).fetchone()
        if acc is None or acc["status"] == "banned":
            return None
        return acc

    def ip_allow(self, ip, kind, limit, window):
        t = now()
        self.q("DELETE FROM ip_events WHERE at<?", (t - 86400,))
        n = self.q(
            "SELECT COUNT(*) FROM ip_events WHERE ip=? AND kind=? AND at>?",
            (ip, kind, t - window),
        ).fetchone()[0]
        if n >= limit:
            return False
        self.q("INSERT INTO ip_events VALUES (?,?,?)", (ip, kind, t))
        return True

    # ---- seasons -------------------------------------------------------
    def set_season_duration(self, seconds):
        self.season_duration = float(seconds) if seconds is not None else None

    def get_player_display_name(self, player_no, name):
        if player_no:
            b = self.q("SELECT badge_id FROM badges WHERE player_no=? AND shown=1", (player_no,)).fetchone()
            if b:
                return f"{name} · {b['badge_id']}"
        return name

    def get_active_season(self, t=None):
        if t is None:
            t = now()
        row = self.q(
            "SELECT * FROM seasons WHERE state IN ('active', 'closing') ORDER BY id ASC LIMIT 1"
        ).fetchone()
        return dict(row) if row else None

    def ensure_current_season(self, t=None):
        if t is None:
            t = now()
        s = self.get_active_season(t)
        if s is not None:
            return s
        last_s = self.q("SELECT * FROM seasons ORDER BY id DESC LIMIT 1").fetchone()
        if last_s is not None and last_s["state"] == "closed":
            next_id = last_s["id"] + 1
            starts_at = last_s["ends_at"]
        else:
            next_id = 1
            if self.season_duration:
                starts_at = t
            else:
                starts_at, ends_at, month_name = compute_month_window(t)

        if self.season_duration:
            ends_at = starts_at + self.season_duration
            name = f"Season {next_id}"
        else:
            dt = datetime.datetime.fromtimestamp(starts_at, datetime.timezone.utc)
            if dt.month == 12:
                next_dt = datetime.datetime(dt.year + 1, 1, 1, 0, 0, 0, tzinfo=datetime.timezone.utc)
            else:
                next_dt = datetime.datetime(dt.year, dt.month + 1, 1, 0, 0, 0, tzinfo=datetime.timezone.utc)
            ends_at = next_dt.timestamp()
            name = f"Season {next_id} · {dt.strftime('%B %Y')}"

        self.q(
            "INSERT OR IGNORE INTO seasons (id, name, starts_at, ends_at, state, reset_factor) VALUES (?, ?, ?, ?, 'active', ?)",
            (next_id, name, starts_at, ends_at, SEASON_RESET_FACTOR),
        )
        return dict(self.q("SELECT * FROM seasons WHERE id=?", (next_id,)).fetchone())

    def get_or_create_season_rating(self, season_id, account_id, track="dojo"):
        row = self.q(
            "SELECT * FROM season_ratings WHERE season_id=? AND account_id=? AND track=?",
            (season_id, account_id, track),
        ).fetchone()
        if row is not None:
            return dict(row)

        acc = self.q("SELECT player_no, rating FROM accounts WHERE id=?", (account_id,)).fetchone()
        if acc is None:
            p = self.q("SELECT rating FROM players WHERE id=?", (account_id,)).fetchone()
            player_no = 0
            acc_rating = p["rating"] if p else 1000.0
        else:
            player_no = acc["player_no"]
            acc_rating = acc["rating"]

        s_row = self.q("SELECT reset_factor FROM seasons WHERE id=?", (season_id,)).fetchone()
        reset_factor = s_row["reset_factor"] if s_row and s_row["reset_factor"] is not None else SEASON_RESET_FACTOR

        prev = self.q(
            "SELECT rating FROM season_ratings WHERE account_id=? AND track=? AND season_id < ? ORDER BY season_id DESC LIMIT 1",
            (account_id, track, season_id),
        ).fetchone()
        if prev is not None:
            r_old = prev["rating"]
            initial_rating = 1000.0 + reset_factor * (r_old - 1000.0)
        else:
            initial_rating = 1000.0

        self.q(
            """
            INSERT OR IGNORE INTO season_ratings (
                season_id, player_no, account_id, track, rating, peak, attacks, wins, distinct_opps, placement_left
            ) VALUES (?, ?, ?, ?, ?, ?, 0, 0, 0, ?)
            """,
            (season_id, player_no, account_id, track, initial_rating, initial_rating, SEASON_PLACEMENT_ATTACKS),
        )
        return dict(self.q(
            "SELECT * FROM season_ratings WHERE season_id=? AND account_id=? AND track=?",
            (season_id, account_id, track),
        ).fetchone())

    def _rate_season_fight(self, fight_id, season_id, attacker_id, defender_id, win, t):
        sr_a = self.get_or_create_season_rating(season_id, attacker_id, track="dojo")
        sr_d = self.get_or_create_season_rating(season_id, defender_id, track="dojo")
        ra = sr_a["rating"]
        rd = sr_d["rating"]

        k_a = SEASON_PLACEMENT_K if sr_a["placement_left"] > 0 else SEASON_STANDARD_K
        expect_a = 1.0 / (1.0 + math.pow(10, (rd - ra) / 400.0))
        expect_d = 1.0 - expect_a

        day_start = (int(t) // 86400) * 86400

        if win:
            raw_delta_a = k_a * (1.0 - expect_a)
            same_opp_wins = self.q(
                """
                SELECT COUNT(*) FROM fights
                WHERE attacker=? AND defender=? AND season_id=? AND ended>=? AND winner=? AND season_delta_a > 0 AND id != ?
                """,
                (attacker_id, defender_id, season_id, day_start, attacker_id, fight_id),
            ).fetchone()[0]

            if same_opp_wins >= SEASON_SAME_DEFENDER_DAILY_FULL_GAIN_MAX:
                delta_a = 0.0
            else:
                delta_a = max(0.0, raw_delta_a)

            raw_loss_d = SEASON_DEFENDER_LOSS_FACTOR * delta_a
            lost_today = self.q(
                """
                SELECT COALESCE(SUM(-season_delta_d), 0.0)
                FROM fights
                WHERE defender=? AND season_id=? AND ended>=? AND season_delta_d < 0 AND id != ?
                """,
                (defender_id, season_id, day_start, fight_id),
            ).fetchone()[0]

            cap_remaining = max(0.0, SEASON_DEFENDER_DAILY_LOSS_CAP - lost_today)
            loss_d = min(raw_loss_d, cap_remaining)
            loss_d = min(loss_d, max(0.0, rd))
            delta_d = -loss_d
        else:
            raw_delta_a = k_a * (0.0 - expect_a)
            loss_a = min(-raw_delta_a, max(0.0, ra))
            delta_a = -loss_a
            delta_d = loss_a

        self.q(
            "UPDATE fights SET season_delta_a = ?, season_delta_d = ? WHERE id = ?",
            (delta_a, delta_d, fight_id),
        )

        new_ra = ra + delta_a
        new_rd = rd + delta_d
        new_peak_a = max(sr_a["peak"], new_ra)
        new_peak_d = max(sr_d["peak"], new_rd)
        new_placement_left = max(0, sr_a["placement_left"] - 1)

        distinct_opps = self.q(
            "SELECT COUNT(DISTINCT defender) FROM fights WHERE attacker=? AND season_id=? AND closed=1 AND status='ok'",
            (attacker_id, season_id),
        ).fetchone()[0]

        self.q(
            """
            UPDATE season_ratings SET
                rating = ?, peak = ?, attacks = attacks + 1, wins = wins + ?,
                distinct_opps = ?, placement_left = ?
            WHERE season_id = ? AND account_id = ? AND track = 'dojo'
            """,
            (new_ra, new_peak_a, 1 if win else 0, distinct_opps, new_placement_left, season_id, attacker_id),
        )
        self.q(
            """
            UPDATE season_ratings SET
                rating = ?, peak = ?
            WHERE season_id = ? AND account_id = ? AND track = 'dojo'
            """,
            (new_rd, new_peak_d, season_id, defender_id),
        )
        return new_ra, new_rd, delta_a, delta_d

    def check_season_rollover(self, t=None, force=False):
        if t is None:
            t = now()
        season = self.q(
            "SELECT * FROM seasons WHERE state IN ('active', 'closing') ORDER BY id ASC LIMIT 1"
        ).fetchone()
        if season is None:
            return False

        if not force and season["state"] == "active":
            if t < season["ends_at"] + SEASON_GRACE_S:
                return False

        season_id = season["id"]
        self.q("UPDATE seasons SET state='closing' WHERE id=?", (season_id,))

        rows = self.q(
            """
            SELECT sr.*, a.name, a.created AS acc_created, a.status AS acc_status
            FROM season_ratings sr
            JOIN accounts a ON sr.account_id = a.id
            WHERE sr.season_id = ? AND sr.track = 'dojo'
              AND sr.attacks >= ? AND sr.distinct_opps >= ?
              AND a.status = 'ok'
              AND a.id NOT IN (SELECT DISTINCT account_id FROM flags WHERE reviewed=0)
            ORDER BY sr.rating DESC, sr.attacks DESC, sr.player_no ASC
            """,
            (season_id, SEASON_QUALIFY_ATTACKS, SEASON_QUALIFY_DISTINCT_OPPS),
        ).fetchall()

        num_qualifiers = len(rows)

        top10_report = []
        for i, r in enumerate(rows[:10]):
            flags_count = self.q("SELECT COUNT(*) FROM flags WHERE account_id=?", (r["account_id"],)).fetchone()[0]
            is_held = bool(self.q("SELECT 1 FROM season_holds WHERE season_id=? AND player_no=?", (season_id, r["player_no"])).fetchone())
            top10_report.append({
                "rank": i + 1,
                "player_no": r["player_no"],
                "name": r["name"],
                "rating": r["rating"],
                "attacks": r["attacks"],
                "distinct_opps": r["distinct_opps"],
                "wins": r["wins"],
                "flags": flags_count,
                "held": is_held,
                "account_age_days": round((t - r["acc_created"]) / 86400, 1),
            })
        self.q(
            "INSERT OR REPLACE INTO season_reports (season_id, created, report_json) VALUES (?, ?, ?)",
            (season_id, t, json.dumps(top10_report)),
        )

        held_player_nos = {
            r[0] for r in self.q("SELECT player_no FROM season_holds WHERE season_id=?", (season_id,)).fetchall()
        }

        for i, r in enumerate(rows):
            rank = i + 1
            tier = compute_tier(r["rating"], rank=rank, num_qualifiers=num_qualifiers, qualified=True)
            self.q(
                """
                INSERT OR IGNORE INTO season_results (
                    season_id, player_no, account_id, track, final_rating, rank, tier, granted_at, held
                ) VALUES (?, ?, ?, 'dojo', ?, ?, ?, ?, ?)
                """,
                (season_id, r["player_no"], r["account_id"], r["rating"], rank, tier, t, 1 if r["player_no"] in held_player_nos else 0),
            )

            account_age = t - r["acc_created"]
            if account_age >= SEASON_REWARD_MIN_ACCOUNT_AGE_S and r["player_no"] not in held_player_nos:
                badge_id = f"S{season_id} {tier}"
                self.q("UPDATE badges SET shown=0 WHERE player_no=?", (r["player_no"],))
                self.q(
                    """
                    INSERT OR IGNORE INTO badges (
                        player_no, badge_id, season_id, shown, account_id
                    ) VALUES (?, ?, ?, 1, ?)
                    """,
                    (r["player_no"], badge_id, season_id, r["account_id"]),
                )

        next_id = season_id + 1
        next_starts = season["ends_at"]
        if self.season_duration:
            next_ends = next_starts + self.season_duration
            next_name = f"Season {next_id}"
        else:
            dt = datetime.datetime.fromtimestamp(next_starts, datetime.timezone.utc)
            if dt.month == 12:
                next_dt = datetime.datetime(dt.year + 1, 1, 1, 0, 0, 0, tzinfo=datetime.timezone.utc)
            else:
                next_dt = datetime.datetime(dt.year, dt.month + 1, 1, 0, 0, 0, tzinfo=datetime.timezone.utc)
            next_ends = next_dt.timestamp()
            next_name = f"Season {next_id} · {dt.strftime('%B %Y')}"

        self.q(
            "INSERT OR IGNORE INTO seasons (id, name, starts_at, ends_at, state, reset_factor) VALUES (?, ?, ?, ?, 'active', ?)",
            (next_id, next_name, next_starts, next_ends, season["reset_factor"]),
        )

        self.q("UPDATE seasons SET state='closed' WHERE id=?", (season_id,))
        self.db.commit()

        try:
            self.backup_season(season_id)
        except Exception as e:
            log_server("error", f"season backup error: {e}")

        return True

    def backup_season(self, season_id, backup_dir=None):
        b_dir = os.path.abspath(backup_dir) if backup_dir else self.get_backups_dir()
        os.makedirs(b_dir, exist_ok=True)
        dest_filename = f"season-{season_id}.db"
        dest_path = os.path.join(b_dir, dest_filename)
        dest_conn = sqlite3.connect(dest_path)
        try:
            self.db.backup(dest_conn)
        finally:
            dest_conn.close()
        size = os.path.getsize(dest_path) if os.path.exists(dest_path) else 0
        self.admin_log("season_backup", dest_filename, {
            "season_id": season_id,
            "filename": dest_filename,
            "path": dest_path,
            "size": size,
        }, admin="system")
        self.db.commit()
        return dest_path

    def get_season_status(self):
        cur = self.get_active_season()
        if not cur:
            return {"active": False, "message": "No active season"}
        sid = cur["id"]
        total_participants = self.q("SELECT COUNT(*) FROM season_ratings WHERE season_id=?", (sid,)).fetchone()[0]
        qualified_count = self.q(
            """
            SELECT COUNT(*) FROM season_ratings sr
            JOIN accounts a ON sr.account_id=a.id
            WHERE sr.season_id=? AND sr.track='dojo' AND sr.attacks>=? AND sr.distinct_opps>=? AND a.status='ok'
            """,
            (sid, SEASON_QUALIFY_ATTACKS, SEASON_QUALIFY_DISTINCT_OPPS),
        ).fetchone()[0]
        top3_rows = self.q(
            """
            SELECT a.name, sr.rating
            FROM season_ratings sr
            JOIN accounts a ON sr.account_id=a.id
            WHERE sr.season_id=? AND sr.track='dojo' AND sr.attacks>=? AND sr.distinct_opps>=? AND a.status='ok'
            ORDER BY sr.rating DESC, a.id ASC LIMIT 3
            """,
            (sid, SEASON_QUALIFY_ATTACKS, SEASON_QUALIFY_DISTINCT_OPPS),
        ).fetchall()
        top3 = [{"name": r["name"], "rating": r["rating"]} for r in top3_rows]
        return {
            "active": True,
            "season_id": sid,
            "name": cur["name"],
            "state": cur["state"],
            "starts_at": cur["starts_at"],
            "ends_at": cur["ends_at"],
            "starts_str": time.strftime("%Y-%m-%d %H:%M:%S UTC", time.gmtime(cur["starts_at"])),
            "ends_str": time.strftime("%Y-%m-%d %H:%M:%S UTC", time.gmtime(cur["ends_at"])),
            "total_participants": total_participants,
            "qualified_count": qualified_count,
            "top3": top3,
        }

    def admin_season_close_now(self, admin="cli"):
        cur = self.get_active_season()
        if not cur:
            raise ApiError(400, "no active season to close")
        sid = cur["id"]
        self.check_season_rollover(force=True)
        next_s = self.get_active_season()
        next_id = next_s["id"] if next_s else sid + 1
        self.admin_log("season_close_now", f"season_{sid}", {"closed_season_id": sid, "next_season_id": next_id}, admin=admin)
        self.db.commit()
        return {"ok": True, "closed_season_id": sid, "next_season_id": next_id}

    def admin_season_regrant(self, body_or_sid, admin="cli"):
        sid = body_or_sid.get("season_id") if isinstance(body_or_sid, dict) else body_or_sid
        sid = int(sid)
        season = self.q("SELECT * FROM seasons WHERE id=?", (sid,)).fetchone()
        if season is None:
            raise ApiError(404, "season not found")

        self.q("DELETE FROM season_holds WHERE season_id=?", (sid,))
        self.q("UPDATE season_results SET held=0 WHERE season_id=?", (sid,))

        results = self.q("SELECT * FROM season_results WHERE season_id=?", (sid,)).fetchall()
        granted = 0
        for r in results:
            badge_id = f"S{sid} {r['tier']}"
            existing = self.q("SELECT 1 FROM badges WHERE season_id=? AND player_no=?", (sid, r["player_no"])).fetchone()
            if not existing:
                self.q("UPDATE badges SET shown=0 WHERE player_no=?", (r["player_no"],))
                self.q(
                    "INSERT INTO badges (player_no, badge_id, season_id, shown, account_id) VALUES (?, ?, ?, 1, ?)",
                    (r["player_no"], badge_id, sid, r["account_id"]),
                )
                granted += 1

        self.admin_log("season_regrant", f"season_{sid}", {"season_id": sid, "granted": granted}, admin=admin)
        self.db.commit()
        return {"ok": True, "season_id": sid, "granted_count": granted}

    def admin_season_hold(self, body_or_pno, admin="cli"):
        pno = body_or_pno.get("player_no") if isinstance(body_or_pno, dict) else body_or_pno
        if isinstance(pno, str) and pno.startswith("#"):
            pno = pno[1:]
        pno = int(pno)
        cur = self.get_active_season()
        sid = cur["id"] if cur else 1
        t = now()
        existing = self.q("SELECT 1 FROM season_holds WHERE season_id=? AND player_no=?", (sid, pno)).fetchone()
        if existing:
            self.q("DELETE FROM season_holds WHERE season_id=? AND player_no=?", (sid, pno))
            held = False
        else:
            self.q("INSERT OR REPLACE INTO season_holds (season_id, player_no, held_at) VALUES (?, ?, ?)", (sid, pno, t))
            held = True
        self.admin_log("season_hold", f"#{pno}", {"season_id": sid, "player_no": pno, "held": held}, admin=admin)
        self.db.commit()
        return {"ok": True, "season_id": sid, "player_no": pno, "held": held}

    def admin_seasons_overview(self):
        status = self.get_season_status()
        report = []
        if status.get("active"):
            rep_row = self.q("SELECT report_json FROM season_reports WHERE season_id=?", (status["season_id"],)).fetchone()
            if rep_row:
                try:
                    report = json.loads(rep_row["report_json"])
                except Exception:
                    report = []
            else:
                rows = self.q(
                    """
                    SELECT sr.*, a.name, a.created AS acc_created
                    FROM season_ratings sr
                    JOIN accounts a ON sr.account_id = a.id
                    WHERE sr.season_id = ? AND sr.track = 'dojo'
                      AND sr.attacks >= ? AND sr.distinct_opps >= ?
                      AND a.status = 'ok'
                    ORDER BY sr.rating DESC, sr.attacks DESC, sr.player_no ASC LIMIT 10
                    """,
                    (status["season_id"], SEASON_QUALIFY_ATTACKS, SEASON_QUALIFY_DISTINCT_OPPS),
                ).fetchall()
                t = now()
                for i, r in enumerate(rows):
                    fc = self.q("SELECT COUNT(*) FROM flags WHERE account_id=?", (r["account_id"],)).fetchone()[0]
                    held = bool(self.q("SELECT 1 FROM season_holds WHERE season_id=? AND player_no=?", (status["season_id"], r["player_no"])).fetchone())
                    report.append({
                        "rank": i + 1,
                        "player_no": r["player_no"],
                        "name": r["name"],
                        "rating": r["rating"],
                        "attacks": r["attacks"],
                        "distinct_opps": r["distinct_opps"],
                        "wins": r["wins"],
                        "flags": fc,
                        "held": held,
                        "account_age_days": round((t - r["acc_created"]) / 86400, 1),
                    })
        past = self.q("SELECT * FROM seasons WHERE state='closed' ORDER BY id DESC").fetchall()
        past_list = [{"id": p["id"], "name": p["name"], "starts_at": p["starts_at"], "ends_at": p["ends_at"]} for p in past]
        return {
            "ok": True,
            "current_season": status,
            "top10": report,
            "past_seasons": past_list,
        }

    def season_current_v2(self, body=None, auth=None):
        caller = self.auth_v2(auth)
        cur = self.ensure_current_season()
        sid = cur["id"]
        sr = self.get_or_create_season_rating(sid, caller["id"], track="dojo")
        qualified = (sr["attacks"] >= SEASON_QUALIFY_ATTACKS and sr["distinct_opps"] >= SEASON_QUALIFY_DISTINCT_OPPS)
        tier = compute_tier(sr["rating"], qualified=qualified)
        return {
            "ok": True,
            "season": sid,
            "season_id": sid,
            "name": cur["name"],
            "starts_at": cur["starts_at"],
            "ends_at": cur["ends_at"],
            "rating": round(sr["rating"], 1),
            "tier": tier,
            "attacks": sr["attacks"],
            "distinct_opps": sr["distinct_opps"],
            "attacks_qualifying": min(sr["attacks"], SEASON_QUALIFY_ATTACKS),
            "distinct_opps_qualifying": min(sr["distinct_opps"], SEASON_QUALIFY_DISTINCT_OPPS),
            "qualified": qualified,
            "placement_left": sr["placement_left"],
        }

    def season_board_v2(self, body=None, auth=None):
        if body is None:
            body = {}
        sid_raw = body.get("season_id") if isinstance(body, dict) else None
        if not sid_raw:
            cur = self.get_active_season()
            if not cur:
                cur = self.q("SELECT * FROM seasons ORDER BY id DESC LIMIT 1").fetchone()
            sid = cur["id"] if cur else 1
        else:
            sid = int(sid_raw)

        track = str(body.get("track", "dojo")) if isinstance(body, dict) else "dojo"
        mx = max(1, min(int(body.get("max", 100) or 100) if isinstance(body, dict) else 100, 100))
        start = max(0, int(body.get("start", 0) or 0) if isinstance(body, dict) else 0)

        me = self.auth_v2(auth) if auth else None
        if not me and isinstance(body, dict) and body.get("around"):
            raise ApiError(401, "authorization required for around")

        season_row = self.q("SELECT * FROM seasons WHERE id=?", (sid,)).fetchone()
        is_closed = bool(season_row and season_row["state"] == "closed")

        if is_closed:
            filter_sql = "sr.season_id = ? AND sr.track = ?"
            if isinstance(body, dict) and body.get("around") and me is not None:
                my_res = self.q("SELECT rank FROM season_results WHERE season_id=? AND account_id=? AND track=?", (sid, me["id"], track)).fetchone()
                pos = (my_res["rank"] - 1) if my_res else 0
                start = max(0, pos - mx // 2)
            rows = self.q(
                f"""
                SELECT a.id, a.name, sr.player_no, sr.final_rating AS v, a.best_fighter, sr.rank, sr.tier
                FROM season_results sr
                JOIN accounts a ON sr.account_id = a.id
                WHERE {filter_sql} ORDER BY sr.rank ASC LIMIT ? OFFSET ?
                """,
                (sid, track, mx, start),
            ).fetchall()
        else:
            filter_sql = (
                "sr.season_id = ? AND sr.track = ? AND sr.attacks >= ? AND sr.distinct_opps >= ? "
                "AND a.status = 'ok' AND a.id NOT IN (SELECT DISTINCT account_id FROM flags WHERE reviewed=0)"
            )
            if isinstance(body, dict) and body.get("around") and me is not None:
                my_sr = self.q("SELECT rating FROM season_ratings WHERE season_id=? AND account_id=? AND track=?", (sid, me["id"], track)).fetchone()
                my_rating = my_sr["rating"] if my_sr else 1000.0
                pos = self.q(
                    f"SELECT COUNT(*) FROM season_ratings sr JOIN accounts a ON sr.account_id = a.id WHERE {filter_sql} AND (sr.rating > ? OR (sr.rating = ? AND a.id < ?))",
                    (sid, track, SEASON_QUALIFY_ATTACKS, SEASON_QUALIFY_DISTINCT_OPPS, my_rating, my_rating, me["id"]),
                ).fetchone()[0]
                start = max(0, pos - mx // 2)
            rows = self.q(
                f"""
                SELECT a.id, a.name, sr.player_no, sr.rating AS v, a.best_fighter, sr.attacks, sr.wins
                FROM season_ratings sr
                JOIN accounts a ON sr.account_id = a.id
                WHERE {filter_sql} ORDER BY sr.rating DESC, sr.attacks DESC, a.id ASC LIMIT ? OFFSET ?
                """,
                (sid, track, SEASON_QUALIFY_ATTACKS, SEASON_QUALIFY_DISTINCT_OPPS, mx, start),
            ).fetchall()

        board = []
        for i, r in enumerate(rows):
            badge_row = self.q("SELECT badge_id FROM badges WHERE player_no=? AND shown=1", (r["player_no"],)).fetchone()
            dname = f"{r['name']} · {badge_row['badge_id']}" if badge_row else r["name"]
            tier = r["tier"] if is_closed else compute_tier(r["v"], qualified=True)
            board.append({
                "Position": start + i,
                "PlayFabId": r["id"],
                "DisplayName": dname,
                "StatValue": int(round(r["v"])),
                "BestFighter": r["best_fighter"] or "",
                "Rating": round(r["v"], 1),
                "Tier": tier,
                "Attacks": None if is_closed else r["attacks"],
                "Wins": None if is_closed else r["wins"],
            })
        return {"season_id": sid, "track": track, "board": board}

    def season_history_v2(self, body=None, auth=None):
        caller = self.auth_v2(auth)
        rows = self.q(
            """
            SELECT sr.*, s.name AS season_name
            FROM season_results sr
            JOIN seasons s ON sr.season_id = s.id
            WHERE sr.account_id = ? AND s.state = 'closed'
            ORDER BY sr.season_id DESC
            """,
            (caller["id"],),
        ).fetchall()
        history = []
        for r in rows:
            b = self.q("SELECT badge_id, shown FROM badges WHERE season_id=? AND player_no=?", (r["season_id"], r["player_no"])).fetchone()
            history.append({
                "season_id": r["season_id"],
                "name": r["season_name"],
                "track": r["track"],
                "final_rating": round(r["final_rating"], 1),
                "rank": r["rank"],
                "tier": r["tier"],
                "granted_at": r["granted_at"],
                "badge": b["badge_id"] if b else None,
                "badge_shown": bool(b and b["shown"]),
            })
        return {"ok": True, "history": history}

    def badge_show_v2(self, body, auth=None):
        caller = self.auth_v2(auth)
        badge_id = body.get("badge_id") or body.get("badge") if isinstance(body, dict) else None
        if not badge_id:
            raise ApiError(400, "missing badge_id")

        owned = self.q(
            "SELECT * FROM badges WHERE account_id=? AND badge_id=?",
            (caller["id"], badge_id),
        ).fetchone()
        if not owned:
            raise ApiError(404, "badge not found or not owned")

        self.q("UPDATE badges SET shown=0 WHERE account_id=?", (caller["id"],))
        self.q("UPDATE badges SET shown=1 WHERE account_id=? AND badge_id=?", (caller["id"], badge_id))
        return {"ok": True, "shown": badge_id}

    def render_hall_of_fame_html(self, req_season=None):
        closed_seasons = self.q("SELECT * FROM seasons WHERE state='closed' ORDER BY id DESC").fetchall()
        if not closed_seasons:
            return """<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Tekken Dojo - Hall of Fame</title>
<style>
  body { background: #12141a; color: #e0e6ed; font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif; padding: 40px; text-align: center; }
  h1 { font-size: 2rem; color: #f1c40f; margin-bottom: 12px; }
  p { color: #8c9ba5; font-size: 1.1rem; }
</style>
</head>
<body>
  <h1>Tekken Dojo · Hall of Fame</h1>
  <p>No completed seasons yet. Hall of Fame entries will appear after Season 1 concludes.</p>
</body>
</html>"""

        selected_sid = None
        if req_season:
            try:
                selected_sid = int(req_season)
            except ValueError:
                selected_sid = None

        if selected_sid is None:
            selected_sid = closed_seasons[0]["id"]

        active_s = self.q("SELECT * FROM seasons WHERE id=?", (selected_sid,)).fetchone()
        if not active_s:
            active_s = closed_seasons[0]
            selected_sid = active_s["id"]

        results = self.q(
            """
            SELECT a.name, sr.rank, sr.tier, sr.final_rating, b.badge_id
            FROM season_results sr
            JOIN accounts a ON sr.account_id = a.id
            LEFT JOIN badges b ON sr.season_id = b.season_id AND sr.player_no = b.player_no
            WHERE sr.season_id = ? AND sr.track = 'dojo'
            ORDER BY sr.rank ASC
            """,
            (selected_sid,),
        ).fetchall()

        import html

        nav_links = "".join([
            f'<a href="/halloffame?season={s["id"]}" class="season-link{" active" if s["id"] == selected_sid else ""}">{html.escape(s["name"])}</a>'
            for s in closed_seasons
        ])

        rows_html = ""
        for r in results:
            badge_str = html.escape(r["badge_id"] or r["tier"])
            tier_class = f"tier-{r['tier'].lower()}"
            is_champion = (r["tier"] == "Champion")
            rows_html += f"""
            <tr class="{'champ-row' if is_champion else ''}">
              <td class="rank-col">{'🏆 ' + str(r['rank']) if is_champion else str(r['rank'])}</td>
              <td class="name-col">{html.escape(r['name'])}</td>
              <td><span class="badge {tier_class}">{html.escape(r['tier'])}</span></td>
              <td class="badge-col">{badge_str}</td>
              <td class="rating-col">{int(round(r['final_rating']))}</td>
            </tr>
            """

        return f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Tekken Dojo - Hall of Fame</title>
<style>
  :root {{
    --bg: #12141a;
    --card-bg: #1a1e27;
    --border: #2a3040;
    --text: #e0e6ed;
    --text-muted: #8c9ba5;
    --gold: #f1c40f;
    --diamond: #00d2d3;
    --platinum: #a29bfe;
  }}
  * {{ box-sizing: border-box; margin: 0; padding: 0; }}
  body {{
    background-color: var(--bg);
    color: var(--text);
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
    padding: 30px 20px;
    max-width: 900px;
    margin: 0 auto;
  }}
  header {{ text-align: center; margin-bottom: 30px; }}
  h1 {{ font-size: 2.2rem; color: var(--gold); margin-bottom: 8px; font-weight: 800; }}
  .subtitle {{ color: var(--text-muted); font-size: 1rem; margin-bottom: 20px; }}
  .seasons-nav {{ display: flex; gap: 8px; justify-content: center; flex-wrap: wrap; margin-bottom: 24px; }}
  .season-link {{
    background: var(--card-bg);
    color: var(--text-muted);
    border: 1px solid var(--border);
    padding: 6px 14px;
    border-radius: 20px;
    text-decoration: none;
    font-size: 0.9rem;
    font-weight: 600;
  }}
  .season-link.active {{ background: var(--gold); color: #000; border-color: var(--gold); }}
  .card {{
    background: var(--card-bg);
    border: 1px solid var(--border);
    border-radius: 8px;
    overflow: hidden;
    box-shadow: 0 4px 16px rgba(0,0,0,0.4);
  }}
  .card-header {{ padding: 16px 20px; border-bottom: 1px solid var(--border); }}
  .card-header h2 {{ font-size: 1.3rem; color: #fff; }}
  table {{ width: 100%; border-collapse: collapse; text-align: left; }}
  th, td {{ padding: 12px 18px; border-bottom: 1px solid var(--border); font-size: 0.95rem; }}
  th {{ background: #151820; color: var(--text-muted); font-size: 0.8rem; text-transform: uppercase; letter-spacing: 0.5px; }}
  tr:last-child td {{ border-bottom: none; }}
  .rank-col {{ font-weight: 700; width: 80px; }}
  .name-col {{ font-weight: 600; color: #fff; }}
  .rating-col {{ font-weight: 700; text-align: right; }}
  .badge-col {{ color: var(--text-muted); }}
  .badge {{
    display: inline-block;
    padding: 3px 8px;
    border-radius: 4px;
    font-size: 0.75rem;
    font-weight: 700;
    text-transform: uppercase;
  }}
  .tier-champion {{ background: #78350f; color: #fde68a; border: 1px solid #d97706; }}
  .tier-diamond {{ background: #0e7490; color: #cffafe; border: 1px solid #0891b2; }}
  .tier-platinum {{ background: #4c1d95; color: #ddd6fe; border: 1px solid #6d28d9; }}
  .tier-gold {{ background: #713f12; color: #fef08a; }}
  .tier-silver {{ background: #374151; color: #e5e7eb; }}
  .tier-bronze {{ background: #451a03; color: #fed7aa; }}
  .champ-row {{ background: rgba(241, 196, 15, 0.05); }}
</style>
</head>
<body>
  <header>
    <h1>Tekken Dojo · Hall of Fame</h1>
    <div class="subtitle">Honoring the greatest fighters of each ranked season</div>
    <nav class="seasons-nav">{nav_links}</nav>
  </header>
  <div class="card">
    <div class="card-header">
      <h2>{html.escape(active_s['name'])}</h2>
    </div>
    <table>
      <thead>
        <tr>
          <th>Rank</th>
          <th>Fighter</th>
          <th>Tier</th>
          <th>Badge</th>
          <th style="text-align: right;">Final Rating</th>
        </tr>
      </thead>
      <tbody>
        {rows_html if rows_html else '<tr><td colspan="5" style="text-align: center; color: var(--text-muted); padding: 30px;">No ranked fighters recorded for this season.</td></tr>'}
      </tbody>
    </table>
  </div>
</body>
</html>"""

    # ---- DOJO CUP TOURNAMENTS ------------------------------------------

    def _is_player_eligible(self, acc, ruleset, min_days=7, min_fights=20, t=None):
        if t is None:
            t = now()
        acc_d = dict(acc)
        created = acc_d.get("created") or 0.0
        if (t - created) / 86400.0 < min_days:
            return False
        aid = acc_d["id"]
        fight_count = self.q("SELECT COUNT(*) FROM fights WHERE attacker=? AND started IS NOT NULL", (aid,)).fetchone()[0]
        if fight_count < min_fights:
            return False
        raw_dojo = acc_d.get("dojo")
        if not raw_dojo or len(raw_dojo) < 10:
            return False
        try:
            dojo = json.loads(raw_dojo)
        except Exception:
            return False
        fighters = dojo.get("fighters") or []
        if not fighters:
            return False
        if ruleset.get("team_size") is not None and len(fighters) != ruleset["team_size"]:
            return False
        if ruleset.get("max_level") is not None:
            max_lvl = ruleset["max_level"]
            if any(f.get("level", 1) > max_lvl for f in fighters):
                return False
        if ruleset.get("max_team_power") is not None:
            max_pwr = ruleset["max_team_power"]
            total_power = acc_d.get("power") or sum(f.get("power", 0) for f in fighters)
            if total_power > max_pwr:
                return False
        if ruleset.get("featured"):
            featured_list = [str(x).lower() for x in ruleset["featured"]]
            has_featured = any(
                any(feat in str(f.get("id", "")).lower() or feat in str(f.get("name", "")).lower() for feat in featured_list)
                for f in fighters
            )
            if not has_featured:
                return False
        return True

    def _ensure_scheduled_cups(self, t=None):
        if t is None:
            t = now()
        templates = self.q("SELECT * FROM cup_templates WHERE active=1").fetchall()
        for tpl in templates:
            existing = self.q(
                "SELECT id FROM cups WHERE template_id=? AND status NOT IN ('finished', 'cancelled') LIMIT 1",
                (tpl["id"],),
            ).fetchone()
            if existing is not None:
                continue
            tz = cup_time.get_berlin_tz()
            dt = datetime.datetime.fromtimestamp(t, tz)
            days_ahead = (tpl["weekday_draw"] - dt.weekday()) % 7
            if days_ahead == 0 and dt.hour >= 18:
                days_ahead = 7
            draw_dt = datetime.datetime(dt.year, dt.month, dt.day, 18, 0, 0, tzinfo=tz) + datetime.timedelta(days=days_ahead)
            sched = cup_time.get_weekend_schedule_for_date(draw_dt.year, draw_dt.month, draw_dt.day)
            year, week_num, _ = draw_dt.isocalendar()
            cup_id = f"cup_{year}_w{week_num}_{tpl['kind']}"

            if self.q("SELECT id FROM cups WHERE id=?", (cup_id,)).fetchone() is not None:
                continue

            self.q(
                """
                INSERT INTO cups (
                    id, template_id, name, kind, ruleset, status,
                    entry_close, starts, ends, size, discord_msg, created_at
                ) VALUES (?, ?, ?, ?, ?, 'entry', ?, ?, ?, 0, NULL, ?)
                """,
                (
                    cup_id,
                    tpl["id"],
                    f"{tpl['name']} {year} W{week_num}",
                    tpl["kind"],
                    tpl["ruleset"],
                    sched["freeze"],
                    sched["starts"],
                    sched["ends"],
                    t,
                ),
            )

    def _draw_cup(self, cup, t):
        cup_id = cup["id"]
        ruleset = json.loads(cup["ruleset"] or "{}")
        min_days = ruleset.get("min_account_days", 7)
        min_fights = ruleset.get("min_fights", 20)

        candidates_raw = self.q(
            """
            SELECT a.* FROM accounts a
            WHERE a.status != 'banned'
              AND a.dojo IS NOT NULL
              AND length(a.dojo) > 10
              AND NOT EXISTS (
                  SELECT 1 FROM cup_optout co WHERE co.account_id = a.id AND co.until > ?
              )
            """,
            (t,),
        ).fetchall()

        eligible = [acc for acc in candidates_raw if self._is_player_eligible(acc, ruleset, min_days, min_fights, t)]
        if len(eligible) < 4:
            eligible = [acc for acc in candidates_raw if self._is_player_eligible(acc, ruleset, min(min_days, 3), min(min_fights, 10), t)]

        if len(eligible) < 4:
            self.q("UPDATE cups SET status='cancelled' WHERE id=?", (cup_id,))
            return

        cur_s = self.get_active_season(t)
        entries_data = []
        for acc in eligible:
            r = acc["rating"]
            if cur_s:
                sr = self.q("SELECT rating FROM season_ratings WHERE season_id=? AND account_id=?", (cur_s["id"], acc["id"])).fetchone()
                if sr:
                    r = sr["rating"]
            entries_data.append({
                "account_id": acc["id"],
                "rating": r,
                "acc": acc,
            })

        tpl = self.q("SELECT size_cap, round_hours FROM cup_templates WHERE id=?", (cup["template_id"],)).fetchone()
        size_cap = tpl["size_cap"] if tpl else 64
        round_hours = tpl["round_hours"] if tpl else 12.0
        if len(entries_data) > size_cap:
            entries_data.sort(key=lambda x: -x["rating"])
            entries_data = entries_data[:size_cap]

        b_data = bracket.generate_bracket(cup_id, entries_data)
        seeded_entries = b_data["seeded_entries"]
        total_rounds = b_data["total_rounds"]

        for e in seeded_entries:
            acc = e["acc"]
            team_raw = acc["dojo"]
            team_hash = hashlib.sha256(team_raw.encode("utf-8")).hexdigest()
            self.q(
                """
                INSERT OR REPLACE INTO cup_entries (cup_id, account_id, seed, team, team_hash, ai_ref, opted_out, result)
                VALUES (?, ?, ?, ?, ?, ?, 0, NULL)
                """,
                (cup_id, acc["id"], e["seed"], team_raw, team_hash, acc["id"]),
            )

        starts = cup["starts"]
        for m in b_data["matches"]:
            r = m["round"]
            r_open = starts + (r - 1) * round_hours * 3600.0
            r_deadline = r_open + (3.0 * 3600.0 if r == total_rounds else round_hours * 3600.0)
            self.q(
                """
                INSERT OR REPLACE INTO cup_matches (
                    id, cup_id, round, slot, a, b, winner, status, opens, deadline, next_match, next_side, a_seed, b_seed
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (
                    m["id"],
                    cup_id,
                    m["round"],
                    m["slot"],
                    m["a"],
                    m["b"],
                    m["winner"],
                    m["status"],
                    r_open,
                    r_deadline,
                    m["next_match"],
                    m["next_side"],
                    m["a_seed"],
                    m["b_seed"],
                ),
            )

        self.q("UPDATE cups SET status='round_1', size=? WHERE id=?", (len(seeded_entries), cup_id))

    def _decide_cup_match_winner(self, match_row, atk_1, atk_2):
        # atk: (account_id, kos, hp_pct, seconds)
        # 1. KOs
        if atk_1[1] != atk_2[1]:
            return atk_1[0] if atk_1[1] > atk_2[1] else atk_2[0]
        # 2. HP % (1 decimal)
        if round(atk_1[2], 1) != round(atk_2[2], 1):
            return atk_1[0] if round(atk_1[2], 1) > round(atk_2[2], 1) else atk_2[0]
        # 3. Time taken (shorter is better)
        if atk_1[3] != atk_2[3]:
            return atk_1[0] if atk_1[3] < atk_2[3] else atk_2[0]
        # 4. Higher seed (smaller seed number)
        seed_1 = match_row["a_seed"] if atk_1[0] == match_row["a"] else match_row["b_seed"]
        seed_2 = match_row["a_seed"] if atk_2[0] == match_row["a"] else match_row["b_seed"]
        return atk_1[0] if seed_1 < seed_2 else atk_2[0]

    def _resolve_cup_match(self, match_row, winner_id, t):
        self.q("UPDATE cup_matches SET winner=?, status='finished' WHERE id=?", (winner_id, match_row["id"]))
        if match_row["next_match"]:
            winner_seed = match_row["a_seed"] if winner_id == match_row["a"] else match_row["b_seed"]
            col_target = match_row["next_side"]
            col_seed = f"{col_target}_seed"
            self.q(
                f"UPDATE cup_matches SET {col_target}=?, {col_seed}=? WHERE id=?",
                (winner_id, winner_seed, match_row["next_match"]),
            )
            target = self.q("SELECT * FROM cup_matches WHERE id=?", (match_row["next_match"],)).fetchone()
            cup = self.q("SELECT status FROM cups WHERE id=?", (match_row["cup_id"],)).fetchone()
            if target and target["a"] and target["b"] and target["status"] == "pending":
                if cup and cup["status"] == f"round_{target['round']}":
                    self.q("UPDATE cup_matches SET status='open' WHERE id=?", (target["id"],))

    def _resolve_no_show_match(self, m, t):
        game_a = self.q("SELECT * FROM cup_games WHERE match_id=? AND attacker=?", (m["id"], m["a"])).fetchone()
        game_b = self.q("SELECT * FROM cup_games WHERE match_id=? AND attacker=?", (m["id"], m["b"])).fetchone()

        if game_a and not game_b:
            winner_id = m["a"]
        elif game_b and not game_a:
            winner_id = m["b"]
        elif not game_a and not game_b:
            winner_id = m["a"] if m["a_seed"] < m["b_seed"] else m["b"]
        else:
            atk_a = (game_a["attacker"], game_a["kos"], game_a["hp_pct"], game_a["seconds"])
            atk_b = (game_b["attacker"], game_b["kos"], game_b["hp_pct"], game_b["seconds"])
            winner_id = self._decide_cup_match_winner(m, atk_a, atk_b)

        self._resolve_cup_match(m, winner_id, t)

    def _advance_cup_round(self, cup_id, cur_round, t):
        max_round = self.q("SELECT MAX(round) FROM cup_matches WHERE cup_id=?", (cup_id,)).fetchone()[0]
        if cur_round >= max_round:
            final_m = self.q("SELECT * FROM cup_matches WHERE cup_id=? AND round=?", (cup_id, max_round)).fetchone()
            win_id = final_m["winner"]
            run_id = final_m["b"] if win_id == final_m["a"] else final_m["a"]
            if win_id:
                self.q("UPDATE accounts SET title='Dojo Cup Champion' WHERE id=?", (win_id,))
                pno = self.q("SELECT player_no FROM accounts WHERE id=?", (win_id,)).fetchone()
                if pno:
                    cup_season_id = -1 * (abs(hash(cup_id)) % 1000000 + 1)
                    self.q(
                        """
                        INSERT OR REPLACE INTO badges (player_no, badge_id, season_id, shown, account_id, cup_id)
                        VALUES (?, 'cup_champion', ?, 1, ?, ?)
                        """,
                        (pno["player_no"], cup_season_id, win_id, cup_id),
                    )
                self.q("UPDATE cup_entries SET result='winner' WHERE cup_id=? AND account_id=?", (cup_id, win_id))
            if run_id:
                pno_run = self.q("SELECT player_no FROM accounts WHERE id=?", (run_id,)).fetchone()
                if pno_run:
                    cup_season_id = -1 * (abs(hash(cup_id)) % 1000000 + 1)
                    self.q(
                        """
                        INSERT OR REPLACE INTO badges (player_no, badge_id, season_id, shown, account_id, cup_id)
                        VALUES (?, 'cup_runner_up', ?, 0, ?, ?)
                        """,
                        (pno_run["player_no"], cup_season_id, run_id, cup_id),
                    )
                self.q("UPDATE cup_entries SET result='runner_up' WHERE cup_id=? AND account_id=?", (cup_id, run_id))
            self.q("UPDATE cups SET status='finished' WHERE id=?", (cup_id,))
        else:
            next_round = cur_round + 1
            self.q("UPDATE cups SET status=? WHERE id=?", (f"round_{next_round}", cup_id))
            self.q(
                "UPDATE cup_matches SET status='open' WHERE cup_id=? AND round=? AND a IS NOT NULL AND b IS NOT NULL AND status='pending'",
                (cup_id, next_round),
            )

    def _check_and_advance_cup(self, cup_id, t):
        cup = self.q("SELECT * FROM cups WHERE id=?", (cup_id,)).fetchone()
        if not cup or not cup["status"].startswith("round_"):
            return
        cur_round = int(cup["status"].replace("round_", ""))
        unfin = self.q(
            "SELECT COUNT(*) FROM cup_matches WHERE cup_id=? AND round=? AND status != 'finished'",
            (cup_id, cur_round),
        ).fetchone()[0]
        if unfin == 0:
            self._advance_cup_round(cup_id, cur_round, t)

    def tick_cups(self, t=None):
        if t is None:
            t = now()

        cups = self.q("SELECT * FROM cups WHERE status NOT IN ('finished', 'cancelled') ORDER BY id ASC").fetchall()
        for cup in cups:
            cup_id = cup["id"]
            while True:
                c = self.q("SELECT * FROM cups WHERE id=?", (cup_id,)).fetchone()
                if not c or c["status"] in ("finished", "cancelled"):
                    break
                status = c["status"]
                advanced = False

                if status == "scheduled":
                    self.q("UPDATE cups SET status='entry' WHERE id=?", (cup_id,))
                    advanced = True

                elif status == "entry":
                    if t >= c["entry_close"]:
                        self._draw_cup(c, t)
                        advanced = True

                elif status.startswith("round_"):
                    cur_round = int(status.replace("round_", ""))
                    open_matches = self.q(
                        "SELECT * FROM cup_matches WHERE cup_id=? AND round=? AND status='open' AND deadline <= ?",
                        (cup_id, cur_round, t),
                    ).fetchall()
                    for m in open_matches:
                        self._resolve_no_show_match(m, t)
                        advanced = True

                    self.q(
                        "UPDATE cup_matches SET status='open' WHERE cup_id=? AND round=? AND a IS NOT NULL AND b IS NOT NULL AND status='pending'",
                        (cup_id, cur_round),
                    )

                    unfin = self.q(
                        "SELECT COUNT(*) FROM cup_matches WHERE cup_id=? AND round=? AND status != 'finished'",
                        (cup_id, cur_round),
                    ).fetchone()[0]
                    if unfin == 0:
                        self._advance_cup_round(cup_id, cur_round, t)
                        advanced = True

                if not advanced:
                    break

        self._ensure_scheduled_cups(t)

    def cup_current_v2(self, body=None, auth=None):
        t = now()
        caller = None
        if auth:
            try:
                caller = self.auth_v2(auth)
            except Exception:
                caller = None

        cup = self.q(
            "SELECT * FROM cups WHERE status NOT IN ('finished', 'cancelled') ORDER BY starts DESC LIMIT 1"
        ).fetchone()
        if not cup:
            cup = self.q("SELECT * FROM cups WHERE status='finished' ORDER BY ends DESC LIMIT 1").fetchone()

        if not cup:
            return {"ok": True, "cup": None, "entry": None, "match": None, "opted_out": False}

        cup_data = {
            "id": cup["id"],
            "name": cup["name"],
            "kind": cup["kind"],
            "status": cup["status"],
            "starts": cup["starts"],
            "starts_str": cup_time.format_berlin_time(cup["starts"]),
            "ends": cup["ends"],
            "ends_str": cup_time.format_berlin_time(cup["ends"]),
            "size": cup["size"],
            "ruleset": json.loads(cup["ruleset"] or "{}"),
        }

        entry_data = None
        match_data = None
        opted_out = False

        if caller:
            opt_row = self.q("SELECT until FROM cup_optout WHERE account_id=? AND until > ?", (caller["id"], t)).fetchone()
            opted_out = opt_row is not None

            entry_row = self.q("SELECT * FROM cup_entries WHERE cup_id=? AND account_id=?", (cup["id"], caller["id"])).fetchone()
            if entry_row:
                entry_data = {
                    "seed": entry_row["seed"],
                    "result": entry_row["result"],
                }

            m_row = self.q(
                """
                SELECT m.*, a1.name as a_name, a1.rating as a_rating, a2.name as b_name, a2.rating as b_rating
                FROM cup_matches m
                LEFT JOIN accounts a1 ON m.a = a1.id
                LEFT JOIN accounts a2 ON m.b = a2.id
                WHERE m.cup_id=? AND (m.a=? OR m.b=?) AND m.status IN ('open', 'pending')
                ORDER BY m.round ASC LIMIT 1
                """,
                (cup["id"], caller["id"], caller["id"]),
            ).fetchone()
            if m_row:
                is_a = caller["id"] == m_row["a"]
                opp_id = m_row["b"] if is_a else m_row["a"]
                opp_name = m_row["b_name"] if is_a else m_row["a_name"]
                opp_seed = m_row["b_seed"] if is_a else m_row["a_seed"]
                opp_rating = m_row["b_rating"] if is_a else m_row["a_rating"]

                caller_attacked = self.q(
                    "SELECT 1 FROM cup_games WHERE match_id=? AND attacker=?", (m_row["id"], caller["id"])
                ).fetchone() is not None
                opp_attacked = self.q(
                    "SELECT 1 FROM cup_games WHERE match_id=? AND attacker=?", (m_row["id"], opp_id)
                ).fetchone() is not None if opp_id else False

                match_data = {
                    "match_id": m_row["id"],
                    "round": m_row["round"],
                    "status": m_row["status"],
                    "opens": m_row["opens"],
                    "deadline": m_row["deadline"],
                    "deadline_str": cup_time.format_berlin_time(m_row["deadline"]) if m_row["deadline"] else None,
                    "opponent_id": opp_id,
                    "opponent_name": opp_name,
                    "opponent_seed": opp_seed,
                    "opponent_rating": opp_rating,
                    "caller_attacked": caller_attacked,
                    "opponent_attacked": opp_attacked,
                }

        return {
            "ok": True,
            "cup": cup_data,
            "entry": entry_data,
            "match": match_data,
            "opted_out": opted_out,
        }

    def cup_optout_v2(self, body, auth=None):
        caller = self.auth_v2(auth)
        t = now()
        optout = body.get("optout", True) if isinstance(body, dict) else True
        if not optout:
            self.q("DELETE FROM cup_optout WHERE account_id=?", (caller["id"],))
            return {"ok": True, "opted_out": False}
        weeks = body.get("weeks", 52) if isinstance(body, dict) else 52
        try:
            weeks = int(weeks)
        except Exception:
            weeks = 52
        until = t + weeks * 7 * 86400.0
        self.q("INSERT OR REPLACE INTO cup_optout (account_id, until) VALUES (?, ?)", (caller["id"], until))
        return {"ok": True, "opted_out": True, "until": until}

    def cup_detail_v2(self, cup_id):
        cup = self.q("SELECT * FROM cups WHERE id=?", (cup_id,)).fetchone()
        if not cup:
            raise ApiError(404, "cup not found")

        entries = self.q(
            """
            SELECT ce.account_id, ce.seed, ce.result, a.name, a.rating
            FROM cup_entries ce
            LEFT JOIN accounts a ON ce.account_id = a.id
            WHERE ce.cup_id=?
            ORDER BY ce.seed ASC
            """,
            (cup_id,),
        ).fetchall()

        matches = self.q(
            """
            SELECT m.*, a1.name as a_name, a2.name as b_name
            FROM cup_matches m
            LEFT JOIN accounts a1 ON m.a = a1.id
            LEFT JOIN accounts a2 ON m.b = a2.id
            WHERE m.cup_id=?
            ORDER BY m.round ASC, m.slot ASC
            """,
            (cup_id,),
        ).fetchall()

        games = self.q(
            """
            SELECT g.*, a.name as attacker_name
            FROM cup_games g
            JOIN cup_matches m ON g.match_id = m.id
            LEFT JOIN accounts a ON g.attacker = a.id
            WHERE m.cup_id=?
            ORDER BY g.at ASC
            """,
            (cup_id,),
        ).fetchall()

        return {
            "ok": True,
            "cup": {
                "id": cup["id"],
                "name": cup["name"],
                "kind": cup["kind"],
                "status": cup["status"],
                "starts": cup["starts"],
                "starts_str": cup_time.format_berlin_time(cup["starts"]),
                "ends": cup["ends"],
                "ends_str": cup_time.format_berlin_time(cup["ends"]),
                "size": cup["size"],
                "ruleset": json.loads(cup["ruleset"] or "{}"),
            },
            "entries": [dict(e) for e in entries],
            "matches": [dict(m) for m in matches],
            "games": [dict(g) for g in games],
        }

    def admin_cups_overview(self):
        templates = self.q("SELECT * FROM cup_templates ORDER BY id ASC").fetchall()
        cups = self.q("SELECT * FROM cups ORDER BY starts DESC LIMIT 20").fetchall()
        active = self.q("SELECT * FROM cups WHERE status NOT IN ('finished', 'cancelled') ORDER BY starts DESC LIMIT 1").fetchone()
        return {
            "ok": True,
            "templates": [dict(t) for t in templates],
            "cups": [
                {
                    **dict(c),
                    "starts_str": cup_time.format_berlin_time(c["starts"]),
                    "ends_str": cup_time.format_berlin_time(c["ends"]),
                }
                for c in cups
            ],
            "active_cup": (
                {
                    **dict(active),
                    "starts_str": cup_time.format_berlin_time(active["starts"]),
                    "ends_str": cup_time.format_berlin_time(active["ends"]),
                }
                if active
                else None
            ),
        }

    def admin_cup_create(self, body, admin="local"):
        tid = body.get("template_id") if isinstance(body, dict) else None
        tpl = self.q("SELECT * FROM cup_templates WHERE id=? OR name=?", (tid, str(tid))).fetchone()
        if not tpl:
            raise ApiError(404, "template not found")

        t = now()
        tz = cup_time.get_berlin_tz()
        dt = datetime.datetime.fromtimestamp(t, tz)
        days_ahead = (tpl["weekday_draw"] - dt.weekday()) % 7
        if days_ahead == 0 and dt.hour >= 18:
            days_ahead = 7
        draw_dt = datetime.datetime(dt.year, dt.month, dt.day, 18, 0, 0, tzinfo=tz) + datetime.timedelta(days=days_ahead)
        sched = cup_time.get_weekend_schedule_for_date(draw_dt.year, draw_dt.month, draw_dt.day)
        year, week_num, _ = draw_dt.isocalendar()
        cup_id = f"cup_{year}_w{week_num}_{tpl['kind']}_{int(t)}"

        self.q(
            """
            INSERT INTO cups (
                id, template_id, name, kind, ruleset, status,
                entry_close, starts, ends, size, discord_msg, created_at
            ) VALUES (?, ?, ?, ?, ?, 'entry', ?, ?, ?, 0, NULL, ?)
            """,
            (
                cup_id,
                tpl["id"],
                f"{tpl['name']} ({cup_id})",
                tpl["kind"],
                tpl["ruleset"],
                sched["freeze"],
                sched["starts"],
                sched["ends"],
                t,
            ),
        )
        self.admin_log("cup_create", cup_id, {"template_id": tid}, admin=admin)
        return {"ok": True, "cup_id": cup_id}

    def admin_cup_cancel(self, body, admin="local"):
        cup_id = body.get("cup_id") if isinstance(body, dict) else None
        if not cup_id:
            raise ApiError(400, "missing cup_id")
        cup = self.q("SELECT * FROM cups WHERE id=?", (cup_id,)).fetchone()
        if not cup:
            raise ApiError(404, "cup not found")
        self.q("UPDATE cups SET status='cancelled' WHERE id=?", (cup_id,))
        self.admin_log("cup_cancel", cup_id, {"reason": body.get("reason", "admin cancel")}, admin=admin)
        return {"ok": True, "cup_id": cup_id}

    def admin_cup_advance(self, body, admin="local"):
        cup_id = body.get("cup_id") if isinstance(body, dict) else None
        if not cup_id:
            raise ApiError(400, "missing cup_id")
        cup = self.q("SELECT * FROM cups WHERE id=?", (cup_id,)).fetchone()
        if not cup:
            raise ApiError(404, "cup not found")
        if not cup["status"].startswith("round_"):
            raise ApiError(400, f"cannot advance cup in status {cup['status']}")

        t = now()
        cur_round = int(cup["status"].replace("round_", ""))
        open_matches = self.q(
            "SELECT * FROM cup_matches WHERE cup_id=? AND round=? AND status != 'finished'",
            (cup_id, cur_round),
        ).fetchall()
        for m in open_matches:
            self._resolve_no_show_match(m, t)

        self._advance_cup_round(cup_id, cur_round, t)
        updated_cup = self.q("SELECT status FROM cups WHERE id=?", (cup_id,)).fetchone()
        self.admin_log("cup_force_advance", cup_id, {"from_round": cur_round, "new_status": updated_cup["status"]}, admin=admin)
        return {"ok": True, "cup_id": cup_id, "new_status": updated_cup["status"]}

    def render_cup_html(self, cup_id=None):
        if cup_id:
            cup = self.q("SELECT * FROM cups WHERE id=?", (cup_id,)).fetchone()
        else:
            cup = self.q("SELECT * FROM cups WHERE status NOT IN ('finished', 'cancelled') ORDER BY starts DESC LIMIT 1").fetchone()
            if not cup:
                cup = self.q("SELECT * FROM cups ORDER BY starts DESC LIMIT 1").fetchone()

        if not cup:
            return """<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Tekken Dojo Cup</title>
<style>
  body { background: #12141a; color: #e0e6ed; font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif; text-align: center; padding: 60px 20px; }
  h1 { color: #f1c40f; margin-bottom: 12px; }
</style>
</head>
<body>
  <h1>Tekken Dojo Cup</h1>
  <p style="color: #8c9ba5;">No tournament currently scheduled.</p>
</body>
</html>"""

        cid = cup["id"]
        matches = self.q(
            """
            SELECT m.*, a1.name as a_name, a2.name as b_name
            FROM cup_matches m
            LEFT JOIN accounts a1 ON m.a = a1.id
            LEFT JOIN accounts a2 ON m.b = a2.id
            WHERE m.cup_id=?
            ORDER BY m.round ASC, m.slot ASC
            """,
            (cid,),
        ).fetchall()

        games = self.q(
            """
            SELECT g.* FROM cup_games g
            JOIN cup_matches m ON g.match_id = m.id
            WHERE m.cup_id=?
            """,
            (cid,),
        ).fetchall()
        games_by_match_attacker = {(g["match_id"], g["attacker"]): g for g in games}

        max_round = max([m["round"] for m in matches]) if matches else 1
        rounds_data = collections.defaultdict(list)
        for m in matches:
            rounds_data[m["round"]].append(m)

        def round_title(r, total):
            if r == total:
                return "Final"
            elif r == total - 1:
                return "Semifinals"
            elif r == total - 2:
                return "Quarterfinals"
            return f"Round {r}"

        cols_html = ""
        for r in range(1, max_round + 1):
            r_matches = rounds_data[r]
            cards_html = ""
            for m in r_matches:
                g_a = games_by_match_attacker.get((m["id"], m["a"])) if m["a"] else None
                g_b = games_by_match_attacker.get((m["id"], m["b"])) if m["b"] else None

                name_a = html.escape(m["a_name"] or "TBD") if m["a"] else "BYE" if (m["status"] == "finished" and not m["a"]) else "TBD"
                name_b = html.escape(m["b_name"] or "TBD") if m["b"] else "BYE" if (m["status"] == "finished" and not m["b"]) else "TBD"

                score_a = f"{g_a['kos']} KO, {g_a['hp_pct']}%" if g_a else ""
                score_b = f"{g_b['kos']} KO, {g_b['hp_pct']}%" if g_b else ""

                win_a = (m["winner"] and m["winner"] == m["a"])
                win_b = (m["winner"] and m["winner"] == m["b"])

                card_status = f'<span class="badge badge-{m["status"]}">{m["status"]}</span>'

                cards_html += f"""
                <div class="match-card">
                  <div class="match-header">
                    <span>Match #{m['slot']}</span>
                    {card_status}
                  </div>
                  <div class="participant {'winner' if win_a else ''}">
                    <span class="seed">#{m['a_seed'] or '-'}</span>
                    <span class="pname">{name_a}</span>
                    <span class="score">{score_a}</span>
                  </div>
                  <div class="participant {'winner' if win_b else ''}">
                    <span class="seed">#{m['b_seed'] or '-'}</span>
                    <span class="pname">{name_b}</span>
                    <span class="score">{score_b}</span>
                  </div>
                </div>
                """

            cols_html += f"""
            <div class="round-col">
              <h3 class="round-title">{round_title(r, max_round)}</h3>
              <div class="round-matches">
                {cards_html}
              </div>
            </div>
            """

        entries = self.q(
            """
            SELECT ce.seed, ce.result, a.name, a.rating
            FROM cup_entries ce
            LEFT JOIN accounts a ON ce.account_id = a.id
            WHERE ce.cup_id=?
            ORDER BY ce.seed ASC
            """,
            (cid,),
        ).fetchall()

        entries_rows = ""
        for e in entries:
            res_str = html.escape(e["result"] or "-")
            entries_rows += f"""
            <tr>
              <td>#{e['seed']}</td>
              <td><strong>{html.escape(e['name'] or 'Unknown')}</strong></td>
              <td>{int(round(e['rating'] or 1000))}</td>
              <td><span class="badge badge-reviewed">{res_str}</span></td>
            </tr>
            """

        winner_banner = ""
        if cup["status"] == "finished":
            champ_entry = self.q(
                "SELECT a.name FROM cup_entries ce JOIN accounts a ON ce.account_id=a.id WHERE ce.cup_id=? AND ce.result='1st'",
                (cid,),
            ).fetchone()
            champ_name = html.escape(champ_entry["name"]) if champ_entry else "Champion"
            winner_banner = f"""
            <div class="champ-banner">
              🏆 Champion: <strong>{champ_name}</strong> 🏆
            </div>
            """

        ruleset = json.loads(cup["ruleset"] or "{}")
        ruleset_parts = []
        if ruleset.get("team_size"): ruleset_parts.append(f"Team Size: {ruleset['team_size']}")
        if ruleset.get("max_level"): ruleset_parts.append(f"Max Level: {ruleset['max_level']}")
        if ruleset.get("max_team_power"): ruleset_parts.append(f"Max Power: {ruleset['max_team_power']}")
        if ruleset.get("featured"): ruleset_parts.append(f"Featured: {', '.join(ruleset['featured'])}")
        ruleset_str = " · ".join(ruleset_parts) if ruleset_parts else "Standard Rules"

        starts_str = cup_time.format_berlin_time(cup["starts"])
        ends_str = cup_time.format_berlin_time(cup["ends"])

        return f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>{html.escape(cup['name'])} - Tekken Dojo Cup</title>
<style>
  :root {{
    --bg: #12141a;
    --card-bg: #1a1e27;
    --border: #2a3040;
    --text: #e0e6ed;
    --text-muted: #8c9ba5;
    --gold: #f1c40f;
    --primary: #1e90ff;
    --green: #2ecc71;
  }}
  * {{ box-sizing: border-box; margin: 0; padding: 0; }}
  body {{
    background-color: var(--bg);
    color: var(--text);
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
    padding: 30px 20px;
    max-width: 1200px;
    margin: 0 auto;
  }}
  header {{ text-align: center; margin-bottom: 24px; }}
  h1 {{ font-size: 2rem; color: var(--gold); margin-bottom: 6px; font-weight: 800; }}
  .subtitle {{ color: var(--text-muted); font-size: 0.95rem; margin-bottom: 6px; }}
  .badge {{ padding: 3px 8px; border-radius: 4px; font-size: 0.75rem; font-weight: 600; text-transform: uppercase; }}
  .badge-open {{ background: #064e3b; color: #a7f3d0; }}
  .badge-pending {{ background: #1f2937; color: #9ca3af; }}
  .badge-finished {{ background: #1e3a5f; color: #93c5fd; }}
  .badge-cancelled {{ background: #450a0a; color: #fecaca; }}
  .badge-reviewed {{ background: #262c3a; color: #d1d5db; }}
  .champ-banner {{
    background: linear-gradient(90deg, #1e3a5f, #3b280c, #1e3a5f);
    border: 1px solid var(--gold);
    color: var(--gold);
    padding: 16px;
    border-radius: 8px;
    text-align: center;
    font-size: 1.25rem;
    margin-bottom: 24px;
  }}
  .bracket-container {{
    display: flex;
    gap: 20px;
    overflow-x: auto;
    padding-bottom: 20px;
    margin-bottom: 32px;
  }}
  .round-col {{
    flex: 1;
    min-width: 220px;
    display: flex;
    flex-direction: column;
  }}
  .round-title {{
    font-size: 1rem;
    color: var(--gold);
    text-align: center;
    padding-bottom: 12px;
    margin-bottom: 12px;
    border-bottom: 1px solid var(--border);
  }}
  .round-matches {{
    display: flex;
    flex-direction: column;
    justify-content: space-around;
    flex: 1;
    gap: 16px;
  }}
  .match-card {{
    background: var(--card-bg);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 10px;
    font-size: 0.85rem;
  }}
  .match-header {{
    display: flex;
    justify-content: space-between;
    align-items: center;
    font-size: 0.75rem;
    color: var(--text-muted);
    margin-bottom: 8px;
  }}
  .participant {{
    display: flex;
    align-items: center;
    padding: 5px 8px;
    border-radius: 4px;
    margin-bottom: 4px;
    background: #141720;
  }}
  .participant.winner {{
    background: #1a3328;
    border-left: 3px solid var(--green);
    font-weight: 700;
  }}
  .seed {{
    width: 28px;
    font-size: 0.75rem;
    color: var(--text-muted);
  }}
  .pname {{
    flex: 1;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }}
  .score {{
    font-size: 0.75rem;
    color: var(--text-muted);
    margin-left: 8px;
  }}
  .card {{
    background: var(--card-bg);
    border: 1px solid var(--border);
    border-radius: 8px;
    padding: 20px;
    margin-bottom: 24px;
  }}
  table {{
    width: 100%;
    border-collapse: collapse;
    font-size: 0.85rem;
    text-align: left;
  }}
  th, td {{
    padding: 8px 12px;
    border-bottom: 1px solid var(--border);
  }}
  th {{
    color: var(--text-muted);
    background: #141720;
  }}
</style>
</head>
<body>
  <header>
    <h1>{html.escape(cup['name'])}</h1>
    <div class="subtitle">Window: {starts_str} to {ends_str} (Europe/Berlin)</div>
    <div class="subtitle" style="font-size: 0.85rem;">{ruleset_str} &middot; Status: <span class="badge badge-{cup['status']}">{cup['status']}</span></div>
  </header>

  {winner_banner}

  <div class="bracket-container">
    {cols_html}
  </div>

  <div class="card">
    <h3 style="font-size: 1.1rem; margin-bottom: 12px; color: var(--gold);">Entrants &amp; Standings</h3>
    <table>
      <thead>
        <tr>
          <th>Seed</th>
          <th>Fighter</th>
          <th>Rating</th>
          <th>Result</th>
        </tr>
      </thead>
      <tbody>
        {entries_rows if entries_rows else '<tr><td colspan="4" style="text-align: center; color: var(--text-muted); padding: 20px;">No entrants recorded yet.</td></tr>'}
      </tbody>
    </table>
  </div>
</body>
</html>"""

    # ---- API -----------------------------------------------------------
    def register(self, body, ip):
        pid = str(body.get("playerId", ""))
        if not ID_RE.match(pid):
            raise ApiError(400, "bad playerId")
        name = clean_name(body.get("name"))
        row = self.q("SELECT token FROM players WHERE id=?", (pid,)).fetchone()
        if row is not None:
            # Re-registering an existing id needs its token, so ids can't be hijacked.
            if not secrets.compare_digest(row["token"], str(body.get("token", ""))):
                raise ApiError(409, "playerId already registered")
            acc_row = self.q("SELECT name FROM accounts WHERE id=?", (pid,)).fetchone()
            old_name = acc_row["name"] if acc_row else (row["name"] if "name" in row.keys() else "")
            if old_name and old_name != name:
                self.q("INSERT INTO name_history (account_id, name, at) VALUES (?, ?, ?)", (pid, old_name, now()))
            self.q("UPDATE players SET name=?, last_seen=? WHERE id=?", (name, now(), pid))
            self.q("UPDATE accounts SET name=?, last_seen=? WHERE id=?", (name, now(), pid))
            return {"token": row["token"], "playerId": pid}
        if not self.ip_allow(ip, "register", REGISTER_PER_HOUR, 3600):
            raise ApiError(429, "too many new accounts from this address")
        tok = secrets.token_hex(24)
        t = now()
        max_row = self.q("SELECT MAX(player_no) FROM accounts").fetchone()
        player_no = (max_row[0] or 0) + 1 if max_row and max_row[0] is not None else 1
        self.q(
            "INSERT INTO players (id, token, name, created, last_seen, rating) VALUES (?,?,?,?,?,?)",
            (pid, tok, name, t, t, START_RATING),
        )
        self.q(
            """
            INSERT INTO accounts (
                id, player_no, name, created, last_seen, status, recovery_hash,
                last_recovered, rating, atk_fights, atk_wins, atk_damage, def_fights, def_wins,
                def_damage_taken, power, best_fighter, dojo, dojo_updated
            ) VALUES (?, ?, ?, ?, ?, 'ok', NULL, NULL, ?, 0, 0, 0, 0, 0, 0, 0, '', NULL, NULL)
            """,
            (pid, player_no, name, t, t, START_RATING),
        )
        self.q(
            "INSERT INTO rating_events (player, fight_id, before, after, expected, k, reason_codes, rule_version, created) "
            "VALUES (?, NULL, 0.0, ?, NULL, NULL, ?, ?, ?)",
            (pid, START_RATING, json.dumps(["baseline"]), RULE_VERSION, t),
        )
        return {"token": tok, "playerId": pid}

    def put_dojo(self, body):
        me = self.auth(body)
        dojo = body.get("dojo")
        if not isinstance(dojo, dict):
            raise ApiError(400, "dojo must be an object")
        fighters = dojo.get("fighters")
        if not isinstance(fighters, list) or not (1 <= len(fighters) <= MAX_DEFENDERS):
            raise ApiError(400, f"dojo needs 1 to {MAX_DEFENDERS} fighters")
        best, best_level = "", -1
        for f in fighters:
            if not isinstance(f, dict):
                raise ApiError(400, "fighter must be an object")
            prog = (f.get("characterInfo") or {}).get("progression") or {}
            level = prog.get("level", 1)
            if not isinstance(level, (int, float)) or level < 0 or level > MAX_FIGHTER_LEVEL:
                raise ApiError(400, "fighter level out of range")
            if level > best_level:
                best_level = level
                best = str(f.get("productid", ""))[:64]
        new_name = clean_name(body.get("name") or dojo.get("name") or me["name"])
        dojo["name"] = new_name
        raw = json.dumps(dojo, separators=(",", ":"))
        if len(raw) > MAX_DOJO_JSON:
            raise ApiError(413, "dojo too large")
        power = body.get("power", 0)
        power = int(power) if isinstance(power, (int, float)) and 0 <= power < 10**9 else 0
        acc_row = self.q("SELECT name FROM accounts WHERE id=?", (me["id"],)).fetchone()
        old_name = acc_row["name"] if acc_row else me["name"]
        if old_name and old_name != new_name:
            self.q("INSERT INTO name_history (account_id, name, at) VALUES (?, ?, ?)", (me["id"], old_name, now()))
        self.q(
            "UPDATE players SET dojo=?, dojo_updated=?, power=?, best_fighter=?, name=? WHERE id=?",
            (raw, now(), power, best, new_name, me["id"]),
        )
        self.q(
            "UPDATE accounts SET dojo=?, dojo_updated=?, power=?, best_fighter=?, name=? WHERE id=?",
            (raw, now(), power, best, new_name, me["id"]),
        )
        return {"ok": True}

    def put_ai(self, body):
        me = self.auth(body)
        fid = str(body.get("fighterId", ""))
        blob = body.get("fighterAi", "")
        if not ID_RE.match(fid) or not isinstance(blob, str) or not (0 < len(blob) <= MAX_AI_JSON):
            raise ApiError(400, "bad fighterId or fighterAi")
        n = self.q("SELECT COUNT(*) FROM ai WHERE owner=?", (me["id"],)).fetchone()[0]
        exists = self.q("SELECT 1 FROM ai WHERE owner=? AND fighter=?", (me["id"], fid)).fetchone()
        if n >= MAX_AIS_PER_PLAYER and not exists:
            raise ApiError(413, "too many fighter AIs")
        self.q(
            "INSERT OR REPLACE INTO ai (owner, fighter, blob, updated) VALUES (?,?,?,?)",
            (me["id"], fid, blob, now()),
        )
        return {"ok": True}

    def get_ai(self, body):
        self.auth(body)
        owner = str(body.get("owner", ""))
        fid = str(body.get("fighterId", ""))
        row = self.q("SELECT blob FROM ai WHERE owner=? AND fighter=?", (owner, fid)).fetchone()
        return {"fighterAi": row["blob"] if row else ""}

    def opponents(self, body):
        if self.is_maintenance():
            raise ApiError(503, "maintenance")
        me = self.auth(body)
        count = max(0, min(int(body.get("count", 3) or 3), 10))
        t = now()
        acc_me = self.q("SELECT status FROM accounts WHERE id=?", (me["id"],)).fetchone()
        is_flagged = bool(acc_me and acc_me["status"] == "flagged")
        status_cond = "a.status = 'flagged'" if is_flagged else "(a.status IS NULL OR a.status <> 'flagged')"
        rows = self.q(
            f"""
            SELECT p.id, p.name, p.rating, p.def_wins, p.def_fights, p.def_damage_taken, p.dojo
            FROM players p
            LEFT JOIN accounts a ON p.id = a.id
            WHERE p.id<>? AND p.dojo IS NOT NULL AND p.banned=0 AND (a.status IS NULL OR a.status <> 'banned') AND p.last_seen>?
              AND {status_cond}
            """,
            (me["id"], t - ACTIVE_WINDOW_S),
        ).fetchall()
        # Closest ratings first, with some shuffle so the same few don't repeat.
        rows = sorted(rows, key=lambda r: abs(r["rating"] - me["rating"]) + random.uniform(0, 150))
        out = []
        for r in rows[:count]:
            dojo = json.loads(r["dojo"])
            rounds = len(dojo.get("fighters", [])) or 1
            self.q(
                "INSERT OR REPLACE INTO offers (attacker, defender, expires, rounds_left, fight_id) VALUES (?,?,?,?,NULL)",
                (me["id"], r["id"], t + OFFER_TTL_S, rounds),
            )
            out.append({
                "playerid": r["id"],
                "name": r["name"],
                "dojorating": int(round(r["rating"])),
                "defendingWins": r["def_wins"],
                "currentTeamDefendingFights": r["def_fights"],
                "currentTeamDefendingDamages": r["def_damage_taken"],
                "dojo": dojo,
            })
        self.q("DELETE FROM offers WHERE expires<?", (t,))
        return {"opponents": out}

    def result(self, body):
        me = self.auth(body)
        did = str(body.get("defender", ""))
        win = bool(body.get("win"))
        dmg = body.get("damage", 0)
        dmg = int(dmg) if isinstance(dmg, (int, float)) and 0 <= dmg < 10**7 else 0
        t = now()
        offer = self.q(
            "SELECT rounds_left, expires, fight_id FROM offers WHERE attacker=? AND defender=?",
            (me["id"], did),
        ).fetchone()
        if offer is None or offer["expires"] < t or offer["rounds_left"] <= 0:
            raise ApiError(409, "no open challenge against that player")
        d = self.q("SELECT id, name, rating, dojo FROM players WHERE id=?", (did,)).fetchone()
        if d is None:
            raise ApiError(404, "defender gone")
        fight_id = offer["fight_id"]
        if fight_id is None:
            cur = self.q(
                "INSERT INTO fights (mode, attacker, defender, started, ended, winner, rounds_a, rounds_d, rated, status, attacker_name, defender_name, defender_team) "
                "VALUES ('dojo', ?, ?, ?, ?, ?, ?, ?, 1, 'ok', ?, ?, ?)",
                (
                    me["id"],
                    did,
                    t,
                    t,
                    me["id"] if win else did,
                    1 if win else 0,
                    0 if win else 1,
                    me["name"],
                    d["name"],
                    d["dojo"],
                ),
            )
            fight_id = cur.lastrowid
            self.q(
                "UPDATE offers SET rounds_left=rounds_left-1, fight_id=? WHERE attacker=? AND defender=?",
                (fight_id, me["id"], did),
            )
            round_no = 1
        else:
            fight = self.q("SELECT rounds_a, rounds_d FROM fights WHERE id=?", (fight_id,)).fetchone()
            rounds_a = fight["rounds_a"] + (1 if win else 0)
            rounds_d = fight["rounds_d"] + (0 if win else 1)
            winner = me["id"] if rounds_a > rounds_d else (did if rounds_d > rounds_a else None)
            self.q(
                "UPDATE fights SET ended=?, rounds_a=?, rounds_d=?, winner=? WHERE id=?",
                (t, rounds_a, rounds_d, winner, fight_id),
            )
            self.q(
                "UPDATE offers SET rounds_left=rounds_left-1 WHERE attacker=? AND defender=?",
                (me["id"], did),
            )
            count = self.q("SELECT COUNT(*) FROM fight_rounds WHERE fight_id=?", (fight_id,)).fetchone()[0]
            round_no = count + 1
        self.q(
            "INSERT INTO fight_rounds (fight_id, round_no, winner, damage, created) VALUES (?, ?, ?, ?, ?)",
            (fight_id, round_no, me["id"] if win else did, dmg, t),
        )
        ra, rd = me["rating"], d["rating"]
        expect_a = 1.0 / (1.0 + math.pow(10, (rd - ra) / 400.0))
        expect_d = 1.0 - expect_a
        raw_delta_a = ELO_K * ((1.0 if win else 0.0) - expect_a)

        if win:
            loss = min(raw_delta_a, max(0.0, rd))
            delta_a = loss
            delta_d = -loss
            clamped = (raw_delta_a - loss) > 1e-9
            codes_a = ["win", "floor"] if clamped else ["win"]
            codes_d = ["loss", "floor"] if clamped else ["loss"]
        else:
            loss = min(-raw_delta_a, max(0.0, ra))
            delta_a = -loss
            delta_d = loss
            clamped = (-raw_delta_a - loss) > 1e-9
            codes_a = ["loss", "floor"] if clamped else ["loss"]
            codes_d = ["win", "floor"] if clamped else ["win"]

        new_ra = ra + delta_a
        new_rd = rd + delta_d

        self.q(
            "UPDATE players SET rating=?, atk_fights=atk_fights+1, atk_wins=atk_wins+?, atk_damage=atk_damage+? WHERE id=?",
            (new_ra, 1 if win else 0, dmg, me["id"]),
        )
        self.q(
            "UPDATE players SET rating=?, def_fights=def_fights+1, def_wins=def_wins+?, def_damage_taken=def_damage_taken+? WHERE id=?",
            (new_rd, 0 if win else 1, dmg, did),
        )
        self.q(
            "UPDATE accounts SET rating=?, atk_fights=atk_fights+1, atk_wins=atk_wins+?, atk_damage=atk_damage+? WHERE id=?",
            (new_ra, 1 if win else 0, dmg, me["id"]),
        )
        self.q(
            "UPDATE accounts SET rating=?, def_fights=def_fights+1, def_wins=def_wins+?, def_damage_taken=def_damage_taken+? WHERE id=?",
            (new_rd, 0 if win else 1, dmg, did),
        )
        self.q(
            "INSERT INTO rating_events (player, fight_id, before, after, expected, k, reason_codes, rule_version, created) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
            (me["id"], fight_id, ra, new_ra, expect_a, ELO_K, json.dumps(codes_a), RULE_VERSION, t),
        )
        self.q(
            "INSERT INTO rating_events (player, fight_id, before, after, expected, k, reason_codes, rule_version, created) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
            (did, fight_id, rd, new_rd, expect_d, ELO_K, json.dumps(codes_d), RULE_VERSION, t),
        )
        return {"ratingBefore": int(round(ra)), "ratingAfter": int(round(new_ra))}

    def leaderboard(self, body):
        me = self.auth(body)
        # Old APKs report fights through /v1/result, which never moves season ratings,
        # so a season board would stay empty for them. /v1 keeps the overall board.
        stat = str(body.get("statName", ""))
        col = "def_wins" if "Defend" in stat else "atk_wins"
        if "Rating" in stat:
            col = "rating"
        mx = max(1, min(int(body.get("max", 100) or 100), 100))
        start = max(0, int(body.get("start", 0) or 0))
        order = f"ORDER BY {col} DESC, id ASC"
        if body.get("around"):
            pos = self.q(
                f"SELECT COUNT(*) FROM players WHERE banned=0 AND ({col}>? OR ({col}=? AND id<?))",
                (me[col], me[col], me["id"]),
            ).fetchone()[0]
            start = max(0, pos - mx // 2)
        rows = self.q(
            f"SELECT id, name, {col} AS v, best_fighter FROM players WHERE banned=0 {order} LIMIT ? OFFSET ?",
            (mx, start),
        ).fetchall()
        board = [
            {
                "PlayFabId": r["id"],
                "DisplayName": r["name"],
                "StatValue": int(round(r["v"])),
                "BestFighter": r["best_fighter"],
                "Position": start + i,
            }
            for i, r in enumerate(rows)
        ]
        return {"Leaderboard": board}

    def me(self, body):
        me = self.auth(body)
        keys = ["name", "rating", "atk_fights", "atk_wins", "def_fights", "def_wins"]
        return {k: me[k] for k in keys}

    def auth_device(self, body, ip="127.0.0.1"):
        dev_raw = str(body.get("device", "")).strip().lower()
        if not DEVICE_RE.match(dev_raw):
            raise ApiError(400, "bad device")
        dev_hash = hmac.new(self.secret, dev_raw.encode("utf-8"), hashlib.sha256).hexdigest()
        t = now()

        # Check banned device
        b_dev = self.q("SELECT account_id FROM banned_devices WHERE device_hash=?", (dev_hash,)).fetchone()
        if b_dev is not None:
            self._check_ban_expiry(b_dev["account_id"])
            if self.q("SELECT 1 FROM banned_devices WHERE device_hash=?", (dev_hash,)).fetchone():
                raise ApiError(403, "banned")

        if self.q("SELECT 1 FROM signed_out_devices WHERE device_hash=?", (dev_hash,)).fetchone():
            # password account logged in on another phone (or logged out here): password needed
            raise ApiError(401, "signed_out")

        row = self.q("SELECT * FROM devices WHERE device_hash=?", (dev_hash,)).fetchone()
        if row is not None:
            # Known device: same account, fresh token, older tokens revoked
            account_id = row["account_id"]
            self._check_ban_expiry(account_id)
            acc = self.q("SELECT * FROM accounts WHERE id=?", (account_id,)).fetchone()
            if acc is None:
                raise ApiError(404, "account not found")
            if acc["status"] == "banned":
                raise ApiError(403, "banned")

            self.q("UPDATE devices SET last_seen=? WHERE device_hash=?", (t, dev_hash))
            self.q("UPDATE accounts SET last_seen=? WHERE id=?", (t, account_id))
            self.q("DELETE FROM sessions WHERE device_hash=?", (dev_hash,))

            raw_tok = secrets.token_hex(32)
            tok_hash = hashlib.sha256(raw_tok.encode("utf-8")).hexdigest()
            self.q(
                "INSERT INTO sessions (token_hash, account_id, device_hash, created, expires) VALUES (?, ?, ?, ?, ?)",
                (tok_hash, account_id, dev_hash, t, t + SESSION_TTL_S),
            )
            # v1 id + token too: the client's Dojo calls must use the account's id, not a
            # PlayFabId from a save restored on this phone (same handover as password login).
            return dict(accounts._v1(self, account_id), token=raw_tok, player_no=acc["player_no"])

        # Check claim path for legacy v1 account
        legacy_id = body.get("legacy_id")
        legacy_token = body.get("legacy_token")
        if legacy_id is not None or legacy_token is not None:
            if not legacy_id or not legacy_token:
                raise ApiError(400, "legacy_id and legacy_token required")
            p_row = self.q("SELECT * FROM players WHERE id=?", (str(legacy_id),)).fetchone()
            if p_row is None or not secrets.compare_digest(p_row["token"], str(legacy_token)):
                raise ApiError(401, "invalid legacy credentials")
            self._check_ban_expiry(p_row["id"])
            acc = self.q("SELECT * FROM accounts WHERE id=?", (p_row["id"],)).fetchone()
            if acc is None:
                raise ApiError(404, "account not found")
            if acc["status"] == "banned":
                raise ApiError(403, "banned")
            # Account must have no device yet
            existing_dev = self.q("SELECT 1 FROM devices WHERE account_id=?", (acc["id"],)).fetchone()
            if existing_dev is not None:
                raise ApiError(409, "account already claimed")

            raw_recovery = secrets.token_hex(16)
            rec_hash = hashlib.sha256(raw_recovery.encode("utf-8")).hexdigest()
            self.q("UPDATE accounts SET recovery_hash=?, last_seen=? WHERE id=?", (rec_hash, t, acc["id"]))
            self.q(
                "INSERT INTO devices (device_hash, account_id, first_seen, last_seen, bound_at, attested) VALUES (?, ?, ?, ?, 0.0, 0)",
                (dev_hash, acc["id"], t, t),
            )
            raw_tok = secrets.token_hex(32)
            tok_hash = hashlib.sha256(raw_tok.encode("utf-8")).hexdigest()
            self.q(
                "INSERT INTO sessions (token_hash, account_id, device_hash, created, expires) VALUES (?, ?, ?, ?, ?)",
                (tok_hash, acc["id"], dev_hash, t, t + SESSION_TTL_S),
            )
            return {
                "token": raw_tok,
                "recovery_code": raw_recovery,
                "player_no": acc["player_no"],
            }

        if body.get("no_create"):
            # clients with password login create accounts through /v2/account/register
            raise ApiError(404, "unknown_device")

        # New device: max 3 new accounts per IP per day
        if not self.ip_allow(ip, "account_v2", NEW_ACCOUNTS_PER_DAY, 24 * 3600):
            raise ApiError(429, "too many new accounts from this address")

        account_id, player_no, raw_recovery, raw_tok = self.create_account_row(body.get("name"), dev_hash, t)
        return {
            "token": raw_tok,
            "recovery_code": raw_recovery,
            "player_no": player_no,
        }

    def create_account_row(self, raw_name, dev_hash, t):
        """New account bound to dev_hash with a fresh session. Returns (id, player_no, recovery, token)."""
        account_id = secrets.token_hex(16)
        max_row = self.q("SELECT MAX(player_no) FROM accounts").fetchone()
        player_no = (max_row[0] or 0) + 1 if max_row and max_row[0] is not None else 1
        name = clean_name(raw_name)

        raw_recovery = secrets.token_hex(16)
        rec_hash = hashlib.sha256(raw_recovery.encode("utf-8")).hexdigest()

        self.q(
            """
            INSERT INTO accounts (
                id, player_no, name, created, last_seen, status, recovery_hash,
                last_recovered, rating, atk_fights, atk_wins, atk_damage, def_fights, def_wins,
                def_damage_taken, power, best_fighter, dojo, dojo_updated
            ) VALUES (?, ?, ?, ?, ?, 'ok', ?, NULL, ?, 0, 0, 0, 0, 0, 0, 0, '', NULL, NULL)
            """,
            (account_id, player_no, name, t, t, rec_hash, START_RATING),
        )
        raw_tok = secrets.token_hex(32)
        tok_hash = hashlib.sha256(raw_tok.encode("utf-8")).hexdigest()
        self.q(
            "INSERT INTO players (id, token, name, created, last_seen, rating) VALUES (?, ?, ?, ?, ?, ?)",
            (account_id, raw_tok, name, t, t, START_RATING),
        )
        self.q(
            "INSERT INTO rating_events (player, fight_id, before, after, expected, k, reason_codes, rule_version, created) "
            "VALUES (?, NULL, 0.0, ?, NULL, NULL, ?, ?, ?)",
            (account_id, START_RATING, json.dumps(["baseline"]), RULE_VERSION, t),
        )
        self.q(
            "INSERT INTO devices (device_hash, account_id, first_seen, last_seen, bound_at, attested) VALUES (?, ?, ?, ?, 0, 0)",
            (dev_hash, account_id, t, t),
        )
        self.q(
            "INSERT INTO sessions (token_hash, account_id, device_hash, created, expires) VALUES (?, ?, ?, ?, ?)",
            (tok_hash, account_id, dev_hash, t, t + SESSION_TTL_S),
        )
        return account_id, player_no, raw_recovery, raw_tok

    def auth_recover(self, body, ip=None):
        rec_code = str(body.get("recovery_code", "")).strip()
        dev_raw = str(body.get("device", "")).strip().lower()
        if not rec_code:
            raise ApiError(400, "bad recovery_code")
        if not DEVICE_RE.match(dev_raw):
            raise ApiError(400, "bad device")

        dev_hash = hmac.new(self.secret, dev_raw.encode("utf-8"), hashlib.sha256).hexdigest()
        rec_hash = hashlib.sha256(rec_code.encode("utf-8")).hexdigest()
        t = now()

        # Check banned device
        b_dev = self.q("SELECT account_id FROM banned_devices WHERE device_hash=?", (dev_hash,)).fetchone()
        if b_dev is not None:
            self._check_ban_expiry(b_dev["account_id"])
            if self.q("SELECT 1 FROM banned_devices WHERE device_hash=?", (dev_hash,)).fetchone():
                raise ApiError(403, "banned")

        acc = self.q("SELECT * FROM accounts WHERE recovery_hash=?", (rec_hash,)).fetchone()
        if acc is None:
            raise ApiError(401, "invalid recovery code")
        self._check_ban_expiry(acc["id"])
        acc = self.q("SELECT * FROM accounts WHERE recovery_hash=?", (rec_hash,)).fetchone()
        if acc["status"] == "banned":
            raise ApiError(403, "banned")

        if acc["last_recovered"] and (t - acc["last_recovered"]) < REBIND_LOCK_S:
            raise ApiError(403, "account rebind locked")

        dev = self.q("SELECT * FROM devices WHERE device_hash=?", (dev_hash,)).fetchone()

        # Retire old bindings
        self.q("DELETE FROM devices WHERE account_id=? AND device_hash<>?", (acc["id"], dev_hash))
        self.q("DELETE FROM sessions WHERE account_id=?", (acc["id"],))
        self.q("DELETE FROM sessions WHERE device_hash=?", (dev_hash,))

        if dev is not None:
            self.q("UPDATE devices SET account_id=?, last_seen=?, bound_at=? WHERE device_hash=?", (acc["id"], t, t, dev_hash))
        else:
            self.q(
                "INSERT INTO devices (device_hash, account_id, first_seen, last_seen, bound_at, attested) VALUES (?, ?, ?, ?, ?, 0)",
                (dev_hash, acc["id"], t, t, t),
            )

        self.q("UPDATE accounts SET last_seen=?, last_recovered=? WHERE id=?", (t, t, acc["id"]))

        raw_tok = secrets.token_hex(32)
        tok_hash = hashlib.sha256(raw_tok.encode("utf-8")).hexdigest()
        self.q(
            "INSERT INTO sessions (token_hash, account_id, device_hash, created, expires) VALUES (?, ?, ?, ?, ?)",
            (tok_hash, acc["id"], dev_hash, t, t + SESSION_TTL_S),
        )
        return {"token": raw_tok, "player_no": acc["player_no"]}

    def admin_login_info(self, account_id):
        row = self.q("SELECT name, failed, created, pw_changed, reset_expires FROM logins WHERE account_id=?",
                     (account_id,)).fetchone()
        return dict(row) if row else None

    def me_v2(self, auth):
        acc = self.auth_v2(auth)
        motd = self.get_setting("motd", "")
        if not (motd and str(motd).strip()):
            t = now()
            row = self.q(
                "SELECT title FROM messages "
                "WHERE kind='news' AND active=1 "
                "AND (starts_at IS NULL OR starts_at <= ?) "
                "AND (ends_at IS NULL OR ends_at >= ?) "
                "ORDER BY id DESC LIMIT 1",
                (t, t),
            ).fetchone()
            motd = row["title"] if row else ""
        res = {
            "player_no": acc["player_no"],
            "name": acc["name"],
            "rating": acc["rating"],
            "motd": motd,
            "vs_rating": acc["vs_rating"],
            "vs_wins": acc["vs_wins"],
            "vs_losses": acc["vs_losses"],
            "vs_quits": acc["vs_quits"],
        }
        if "title" in acc.keys() and acc["title"]:
            res["title"] = acc["title"]
        lg = self.q("SELECT name FROM logins WHERE account_id=?", (acc["id"],)).fetchone()
        res["login_name"] = lg["name"] if lg else None
        return res

    def write_flag(self, account_id, kind, detail):
        t = now()
        detail_json = json.dumps(detail) if not isinstance(detail, str) else detail
        self.q(
            "INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, ?, ?, ?, 0)",
            (account_id, kind, detail_json, t),
        )

    def _expire_abandoned_v2_fights(self, account_id, t, exclude_fight_id=None):
        abandoned = self.q(
            """
            SELECT id, defender, started, defender_team
            FROM fights
            WHERE attacker=? AND snapshot_hash IS NOT NULL AND closed=0 AND started < ?
            """,
            (account_id, t - FIGHT_EXPIRY_S),
        ).fetchall()
        for f in abandoned:
            if exclude_fight_id is not None and f["id"] == exclude_fight_id:
                continue
            fid = f["id"]
            did = f["defender"]
            dur = t - f["started"]
            try:
                team = json.loads(f["defender_team"] or "{}")
                rounds = max(1, len(team.get("fighters") or []))
            except Exception:
                rounds = 1
            self.q(
                """
                UPDATE fights SET
                    ended=?, duration_s=?, damage=0, closed=1, winner=?,
                    rounds_a=0, rounds_d=?, rated=1, status='expired'
                WHERE id=?
                """,
                (t, dur, did, rounds, fid),
            )
            self._rate_v2_fight(fid, account_id, did, False, 0, dur, t)

    def _check_win_rate_flag(self, account_id, t):
        row = self.q(
            """
            SELECT COUNT(*) AS total,
                   SUM(CASE WHEN winner=? THEN 1 ELSE 0 END) AS wins
            FROM fights
            WHERE attacker=? AND snapshot_hash IS NOT NULL AND closed=1 AND rated=1
            """,
            (account_id, account_id),
        ).fetchone()
        total = row["total"] or 0
        wins = row["wins"] or 0
        if total >= 50 and (wins / total) > 0.90:
            existing = self.q(
                "SELECT 1 FROM flags WHERE account_id=? AND kind='win_rate' AND reviewed=0",
                (account_id,),
            ).fetchone()
            if not existing:
                self.q(
                    "INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, 'win_rate', ?, ?, 0)",
                    (account_id, json.dumps({"total": total, "wins": wins, "rate": wins / total}), t),
                )

    def _check_vs_quits_flag(self, account_id, t=None):
        if t is None:
            t = now()
        cutoff_7d = t - 7.0 * 86400.0
        acc = self.q("SELECT player_no FROM accounts WHERE id = ?", (account_id,)).fetchone()
        p_no = acc["player_no"] if acc else None

        cnt_flags = self.q(
            "SELECT COUNT(*) FROM flags WHERE account_id = ? AND kind = 'vs_quit' AND at >= ?",
            (account_id, cutoff_7d),
        ).fetchone()[0]

        cnt_matches = 0
        if p_no is not None:
            cnt_matches = self.q(
                """
                SELECT COUNT(*) FROM vs_matches
                WHERE dropped_no = ? AND status = 'no_contest'
                  AND COALESCE(ended_at, started_at) >= ?
                  AND host_frames >= ? AND guest_frames >= ?
                """,
                (p_no, cutoff_7d, VS_FOUGHT_FRAMES, VS_FOUGHT_FRAMES),
            ).fetchone()[0]

        cnt = max(cnt_flags, cnt_matches)
        if cnt >= 5:
            existing = self.q(
                "SELECT 1 FROM flags WHERE account_id = ? AND kind IN ('vs_quits', 'excessive_vs_quits') AND at >= ?",
                (account_id, cutoff_7d),
            ).fetchone()
            if not existing:
                self.write_flag(account_id, "vs_quits", {"count": cnt, "window_days": 7, "threshold": 5})

    def _rate_v2_fight(self, fight_id, attacker_id, defender_id, win, damage, duration, t):
        acc_a = self.q("SELECT * FROM accounts WHERE id=?", (attacker_id,)).fetchone()
        acc_d = self.q("SELECT * FROM accounts WHERE id=?", (defender_id,)).fetchone()
        ra, rd = acc_a["rating"], acc_d["rating"]

        expect_a = 1.0 / (1.0 + math.pow(10, (rd - ra) / 400.0))
        expect_d = 1.0 - expect_a
        raw_delta_a = ELO_K * ((1.0 if win else 0.0) - expect_a)

        if win:
            loss = min(raw_delta_a, max(0.0, rd))
            clamped_floor = (raw_delta_a - loss) > 1e-9

            day_start = (int(t) // 86400) * 86400
            lost_today = self.q(
                """
                SELECT COALESCE(SUM(re.before - re.after), 0.0)
                FROM rating_events re
                LEFT JOIN fights f ON re.fight_id = f.id
                WHERE re.player=? AND re.created>=? AND re.before > re.after
                  AND (f.defender=? OR f.id IS NULL)
                """,
                (defender_id, day_start, defender_id),
            ).fetchone()[0]

            cap_remaining = max(0.0, DEFENDER_DAILY_LOSS_CAP - lost_today)
            clamped_cap = False
            if loss > cap_remaining:
                loss = cap_remaining
                clamped_cap = True

            delta_a = loss
            delta_d = -loss
            codes_a = ["win"]
            codes_d = ["loss"]
            if clamped_floor:
                codes_a.append("floor")
                codes_d.append("floor")
            if clamped_cap:
                codes_a.append("defender_cap")
                codes_d.append("defender_cap")
        else:
            loss = min(-raw_delta_a, max(0.0, ra))
            delta_a = -loss
            delta_d = loss
            clamped = (-raw_delta_a - loss) > 1e-9
            codes_a = ["loss", "floor"] if clamped else ["loss"]
            codes_d = ["win", "floor"] if clamped else ["win"]

        new_ra = ra + delta_a
        new_rd = rd + delta_d

        self.q(
            "UPDATE accounts SET rating=?, atk_fights=atk_fights+1, atk_wins=atk_wins+?, atk_damage=atk_damage+? WHERE id=?",
            (new_ra, 1 if win else 0, damage, attacker_id),
        )
        self.q(
            "UPDATE accounts SET rating=?, def_fights=def_fights+1, def_wins=def_wins+?, def_damage_taken=def_damage_taken+? WHERE id=?",
            (new_rd, 0 if win else 1, damage, defender_id),
        )
        self.q(
            "UPDATE players SET rating=?, atk_fights=atk_fights+1, atk_wins=atk_wins+?, atk_damage=atk_damage+? WHERE id=?",
            (new_ra, 1 if win else 0, damage, attacker_id),
        )
        self.q(
            "UPDATE players SET rating=?, def_fights=def_fights+1, def_wins=def_wins+?, def_damage_taken=def_damage_taken+? WHERE id=?",
            (new_rd, 0 if win else 1, damage, defender_id),
        )
        self.q(
            "INSERT INTO rating_events (player, fight_id, before, after, expected, k, reason_codes, rule_version, created) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
            (attacker_id, fight_id, ra, new_ra, expect_a, ELO_K, json.dumps(codes_a), RULE_VERSION, t),
        )
        self.q(
            "INSERT INTO rating_events (player, fight_id, before, after, expected, k, reason_codes, rule_version, created) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
            (defender_id, fight_id, rd, new_rd, expect_d, ELO_K, json.dumps(codes_d), RULE_VERSION, t),
        )

        self._check_win_rate_flag(attacker_id, t)
        return ra, new_ra, delta_a

    def fight_start_v2(self, body, auth=None):
        if self.is_maintenance():
            raise ApiError(503, "maintenance")
        caller = self.auth_v2(auth)
        t = now()
        self._expire_abandoned_v2_fights(caller["id"], t)

        cup_match_id = body.get("cup_match") if isinstance(body, dict) else None
        if cup_match_id:
            m = self.q("SELECT * FROM cup_matches WHERE id=?", (cup_match_id,)).fetchone()
            if m is None:
                raise ApiError(404, "cup match not found")
            if m["status"] != "open":
                raise ApiError(400, f"cup match is {m['status']}, not open")
            if caller["id"] not in (m["a"], m["b"]):
                raise ApiError(403, "not a participant in this cup match")
            did = m["b"] if caller["id"] == m["a"] else m["a"]
            if not did:
                raise ApiError(400, "match opponent is not assigned")

            # Check for second attack refusal (already played or active fight)
            existing_game = self.q("SELECT id FROM cup_games WHERE match_id=? AND attacker=?", (cup_match_id, caller["id"])).fetchone()
            existing_fight = self.q("SELECT id FROM fights WHERE cup_game=? AND attacker=? AND closed=0", (cup_match_id, caller["id"])).fetchone()
            if existing_game is not None or existing_fight is not None:
                raise ApiError(409, "second attack refused")

            # Load defender's frozen team snapshot from cup_entries
            entry = self.q("SELECT * FROM cup_entries WHERE cup_id=? AND account_id=?", (m["cup_id"], did)).fetchone()
            if entry is None or not entry["team"]:
                raise ApiError(404, "defender frozen team not found")
            snapshot_raw = entry["team"]
            snapshot_hash = entry["team_hash"] or hashlib.sha256(snapshot_raw.encode("utf-8")).hexdigest()
            dojo_obj = json.loads(snapshot_raw)

            def_acc = self.q("SELECT * FROM accounts WHERE id=?", (did,)).fetchone()
            if def_acc is None:
                raise ApiError(404, "defender not found")

            # Load AI blob if present
            ai_blob = None
            if "ai_ref" in entry.keys() and entry["ai_ref"]:
                ai_row = self.q("SELECT blob FROM ai WHERE owner=? LIMIT 1", (did,)).fetchone()
                if ai_row:
                    ai_blob = ai_row["blob"]

            cur_s = self.get_active_season(t)
            season_id = cur_s["id"] if cur_s else None

            cur = self.q(
                """
                INSERT INTO fights (
                    mode, attacker, defender, started, ended, winner, rounds_a, rounds_d,
                    rated, status, attacker_name, defender_name, defender_team, attacker_team,
                    snapshot_hash, damage, duration_s, flags, closed, season_id, cup_game
                ) VALUES ('cup', ?, ?, ?, NULL, NULL, 0, 0, 1, 'ok', ?, ?, ?, ?, ?, NULL, NULL, NULL, 0, ?, ?)
                """,
                (
                    caller["id"],
                    did,
                    t,
                    caller["name"],
                    def_acc["name"],
                    snapshot_raw,
                    caller["dojo"],
                    snapshot_hash,
                    season_id,
                    cup_match_id,
                ),
            )
            fight_id = cur.lastrowid
            resp = {
                "fight_id": fight_id,
                "cup_match": cup_match_id,
                "defender": did,
                "defender_name": def_acc["name"],
                "name": def_acc["name"],
                "player_no": def_acc["player_no"],
                "rating": def_acc["rating"],
                "dojo": dojo_obj,
                "snapshot_hash": snapshot_hash,
            }
            if ai_blob:
                resp["ai"] = ai_blob
            return resp

        did = str(body.get("defender", "")) if isinstance(body, dict) else ""
        if not did:
            raise ApiError(400, "missing defender")
        if did == caller["id"]:
            raise ApiError(400, "cannot fight yourself")

        day_start = (int(t) // 86400) * 86400
        started_today = self.q(
            "SELECT COUNT(*) FROM fights WHERE attacker=? AND snapshot_hash IS NOT NULL AND started>=?",
            (caller["id"], day_start),
        ).fetchone()[0]
        if started_today >= MAX_V2_DAILY_STARTS:
            raise ApiError(429, "daily fight limit reached")

        def_acc = self.q("SELECT * FROM accounts WHERE id=?", (did,)).fetchone()
        if def_acc is None:
            raise ApiError(404, "defender not found")
        if def_acc["status"] == "banned":
            raise ApiError(403, "defender is banned")
        if (caller["status"] == "flagged") != (def_acc["status"] == "flagged"):
            raise ApiError(403, "cannot fight this defender")
        if not def_acc["dojo"]:
            raise ApiError(400, "defender has no dojo")

        try:
            dojo_obj = json.loads(def_acc["dojo"])
        except Exception:
            raise ApiError(400, "invalid defender dojo")

        snapshot_raw = def_acc["dojo"]
        snapshot_hash = hashlib.sha256(snapshot_raw.encode("utf-8")).hexdigest()

        cur_s = self.get_active_season(t)
        season_id = cur_s["id"] if cur_s else None

        cur = self.q(
            """
            INSERT INTO fights (
                mode, attacker, defender, started, ended, winner, rounds_a, rounds_d,
                rated, status, attacker_name, defender_name, defender_team, attacker_team,
                snapshot_hash, damage, duration_s, flags, closed, season_id
            ) VALUES ('dojo', ?, ?, ?, NULL, NULL, 0, 0, 0, 'ok', ?, ?, ?, ?, ?, NULL, NULL, NULL, 0, ?)
            """,
            (
                caller["id"],
                did,
                t,
                caller["name"],
                def_acc["name"],
                snapshot_raw,
                caller["dojo"],
                snapshot_hash,
                season_id,
            ),
        )
        fight_id = cur.lastrowid
        return {
            "fight_id": fight_id,
            "defender": did,
            "defender_name": def_acc["name"],
            "name": def_acc["name"],
            "player_no": def_acc["player_no"],
            "rating": def_acc["rating"],
            "dojo": dojo_obj,
            "snapshot_hash": snapshot_hash,
        }

    def fight_end_v2(self, body, auth=None):
        caller = self.auth_v2(auth)
        t = now()
        self._expire_abandoned_v2_fights(caller["id"], t, exclude_fight_id=body.get("fight_id") if isinstance(body, dict) else None)

        # 5. Idempotency: Purge rows older than 24h
        self.q("DELETE FROM idempotency WHERE at < ?", (t - 86400,))
        idem = body.get("idem") if isinstance(body, dict) else None
        if idem:
            idem_key = str(idem)
            cached = self.q(
                "SELECT response FROM idempotency WHERE account_id=? AND key=?",
                (caller["id"], idem_key),
            ).fetchone()
            if cached is not None:
                return json.loads(cached["response"])

        fight_id = body.get("fight_id") if isinstance(body, dict) else None
        if fight_id is None:
            raise ApiError(400, "missing fight_id")

        # 4a. Check fight existence, ownership, and not closed
        fight = self.q("SELECT * FROM fights WHERE id=?", (fight_id,)).fetchone()
        if fight is None:
            raise ApiError(404, "fight not found")
        if fight["attacker"] != caller["id"]:
            raise ApiError(403, "not your fight")
        if fight["closed"]:
            raise ApiError(409, "fight already closed")

        # Parse defender dojo & count fighters
        defender_team_raw = fight["defender_team"] or "{}"
        try:
            defender_dojo = json.loads(defender_team_raw)
        except Exception:
            defender_dojo = {}
        defender_fighters = defender_dojo.get("fighters") or []
        num_fighters = max(1, len(defender_fighters))

        # 4e. Check rounds
        rounds = body.get("rounds")
        if not isinstance(rounds, int) or isinstance(rounds, bool) or rounds < 1 or rounds > num_fighters:
            raise ApiError(400, f"rounds must be an integer between 1 and {num_fighters}")

        # 4b. Check damage
        total_hp = team_total_hp(defender_dojo)
        damage = body.get("damage")
        if not isinstance(damage, int) or isinstance(damage, bool) or damage < 0:
            raise ApiError(400, "damage must be a non-negative integer")
        if damage > total_hp:
            self.write_flag(caller["id"], "impossible_damage", {
                "fight_id": fight_id,
                "damage": damage,
                "total_hp": total_hp,
            })
            raise ApiError(422, "impossible damage", keep=True)

        # 4c. Check win vs KOs. A Dojo fight is one round per defender fighter and the attacker
        # wins with a majority of KOs (2 of 3), so a win does not need every defender KO'd.
        win = body.get("win")
        if not isinstance(win, bool):
            raise ApiError(400, "win must be boolean")
        n_def = len(defender_fighters)
        need = n_def // 2 + 1
        hps = sorted(fighter_max_hp(f) for f in defender_fighters)
        is_cup = bool("cup_game" in fight.keys() and fight["cup_game"])
        kos = body.get("kos") if isinstance(body, dict) else None
        if kos is not None:
            if not isinstance(kos, int) or isinstance(kos, bool) or kos < 0 or kos > n_def:
                raise ApiError(400, f"kos must be an integer between 0 and {n_def}")
        elif win:
            kos = need
        else:
            # Old clients don't send kos: count how many of the weakest defenders the damage covers.
            kos, cum = 0, 0
            for hp in hps:
                if cum + hp > damage or kos + 1 >= need:
                    break
                cum += hp
                kos += 1
        if win != (kos >= need):
            self.write_flag(caller["id"], "win_without_ko", {
                "fight_id": fight_id, "win": win, "kos": kos, "needed": need,
            })
            raise ApiError(422, "win does not match knockouts", keep=True)
        # Each KO removed a whole defender, so the damage must at least cover the weakest kos of them.
        req_hp = sum(hps[:kos])
        if damage < req_hp:
            self.write_flag(caller["id"], "impossible_kos", {
                "fight_id": fight_id, "damage": damage, "required_hp": req_hp, "kos": kos,
            })
            raise ApiError(422, "kos exceed damage", keep=True)

        # 4d. Check duration
        duration = t - fight["started"]
        if duration < MIN_ROUND_S * rounds:
            self.write_flag(caller["id"], "too_fast", {
                "fight_id": fight_id,
                "duration": duration,
                "min_duration": MIN_ROUND_S * rounds,
                "rounds": rounds,
            })
            raise ApiError(422, "too fast", keep=True)

        if duration > FIGHT_EXPIRY_S:
            # Expired fight: close as loss for attacker, rated
            self.q(
                """
                UPDATE fights SET
                    ended=?, duration_s=?, damage=?, closed=1, winner=?,
                    rounds_a=0, rounds_d=?, rated=1, status='expired'
                WHERE id=?
                """,
                (t, duration, 0, fight["defender"], num_fighters, fight_id),
            )
            self._rate_v2_fight(fight_id, caller["id"], fight["defender"], False, 0, duration, t)
            raise ApiError(400, "fight expired", keep=True)

        # Success: close fight, store win/damage/duration, rate ONCE
        self.q(
            """
            UPDATE fights SET
                ended=?, duration_s=?, damage=?, closed=1, winner=?,
                rounds_a=?, rounds_d=?, rated=1
            WHERE id=?
            """,
            (
                t,
                duration,
                damage,
                caller["id"] if win else fight["defender"],
                rounds if win else 0,
                0 if win else rounds,
                fight_id,
            ),
        )
        ra, new_ra, delta_a = self._rate_v2_fight(
            fight_id, caller["id"], fight["defender"], win, damage, duration, t
        )
        if fight["season_id"] is not None:
            self._rate_season_fight(
                fight_id, fight["season_id"], caller["id"], fight["defender"], win, t
            )
        out = {
            "ratingBefore": int(round(ra)),
            "ratingAfter": int(round(new_ra)),
            "delta": int(round(new_ra - ra)),
        }
        if is_cup:
            match_id = fight["cup_game"]
            hp_pct = round((damage / total_hp * 100.0), 1) if total_hp > 0 else 0.0
            sec = round(duration, 1)
            cur = self.q(
                """
                INSERT INTO cup_games (match_id, attacker, fight_id, kos, hp_pct, seconds, at)
                VALUES (?, ?, ?, ?, ?, ?, ?)
                """,
                (match_id, caller["id"], fight_id, kos, hp_pct, sec, t),
            )
            game_id = cur.lastrowid

            # Check if match is now decided
            match_row = self.q("SELECT * FROM cup_matches WHERE id=?", (match_id,)).fetchone()
            match_decided = False
            winner_id = None
            if match_row and match_row["status"] == "open":
                opp_id = match_row["b"] if caller["id"] == match_row["a"] else match_row["a"]
                opp_game = self.q("SELECT * FROM cup_games WHERE match_id=? AND attacker=?", (match_id, opp_id)).fetchone()
                if opp_game is not None:
                    atk_caller = (caller["id"], kos, hp_pct, sec)
                    atk_opp = (opp_game["attacker"], opp_game["kos"], opp_game["hp_pct"], opp_game["seconds"])
                    winner_id = self._decide_cup_match_winner(match_row, atk_caller, atk_opp)
                    match_decided = True
                    self._resolve_cup_match(match_row, winner_id, t)
                    self._check_and_advance_cup(match_row["cup_id"], t)

            out["cup"] = {
                "match_id": match_id,
                "game_id": game_id,
                "score": {
                    "kos": kos,
                    "hp_pct": hp_pct,
                    "seconds": sec,
                },
                "decided": match_decided,
                "winner": winner_id,
            }
        if idem:
            self.q(
                "INSERT OR REPLACE INTO idempotency (account_id, key, response, at) VALUES (?, ?, ?, ?)",
                (caller["id"], str(idem), json.dumps(out), t),
            )
        return out

    def leaderboard_v2(self, body=None, auth=None):
        if body is None:
            body = {}
        me = self.auth_v2(auth) if auth else None
        if not me and isinstance(body, dict) and body.get("around"):
            raise ApiError(401, "authorization required for around")

        cur_season = self.get_active_season()
        if cur_season is not None:
            sid = cur_season["id"]
            mx = max(1, min(int(body.get("max", 100) or 100) if isinstance(body, dict) else 100, 100))
            start = max(0, int(body.get("start", 0) or 0) if isinstance(body, dict) else 0)

            filter_sql = (
                "sr.season_id = ? AND sr.track = 'dojo' AND sr.attacks >= ? AND sr.distinct_opps >= ? "
                "AND a.status = 'ok' AND a.id NOT IN (SELECT DISTINCT account_id FROM flags WHERE reviewed=0)"
            )
            if isinstance(body, dict) and body.get("around") and me is not None:
                my_sr = self.q(
                    "SELECT rating FROM season_ratings WHERE season_id=? AND account_id=? AND track='dojo'",
                    (sid, me["id"]),
                ).fetchone()
                my_rating = my_sr["rating"] if my_sr else 1000.0
                pos = self.q(
                    f"SELECT COUNT(*) FROM season_ratings sr JOIN accounts a ON sr.account_id = a.id "
                    f"WHERE {filter_sql} AND (sr.rating > ? OR (sr.rating = ? AND a.id < ?))",
                    (sid, SEASON_QUALIFY_ATTACKS, SEASON_QUALIFY_DISTINCT_OPPS, my_rating, my_rating, me["id"]),
                ).fetchone()[0]
                start = max(0, pos - mx // 2)

            rows = self.q(
                f"SELECT a.id, a.name, sr.player_no, sr.rating AS v, a.best_fighter "
                f"FROM season_ratings sr "
                f"JOIN accounts a ON sr.account_id = a.id "
                f"WHERE {filter_sql} ORDER BY sr.rating DESC, sr.attacks DESC, a.id ASC LIMIT ? OFFSET ?",
                (sid, SEASON_QUALIFY_ATTACKS, SEASON_QUALIFY_DISTINCT_OPPS, mx, start),
            ).fetchall()

            board = [
                {
                    "PlayFabId": r["id"],
                    "DisplayName": self.get_player_display_name(r["player_no"], r["name"]),
                    "StatValue": int(round(r["v"])),
                    "BestFighter": r["best_fighter"] or "",
                    "Position": start + i,
                }
                for i, r in enumerate(rows)
            ]
            return {"Leaderboard": board}

        stat = str(body.get("statName", "")) if isinstance(body, dict) else ""
        col = "def_wins" if "Defend" in stat else "atk_wins"
        if "Rating" in stat:
            col = "rating"
        mx = max(1, min(int(body.get("max", 100) or 100) if isinstance(body, dict) else 100, 100))
        start = max(0, int(body.get("start", 0) or 0) if isinstance(body, dict) else 0)
        order = f"ORDER BY {col} DESC, id ASC"

        filter_sql = "status='ok' AND id NOT IN (SELECT DISTINCT account_id FROM flags WHERE reviewed=0)"
        if isinstance(body, dict) and body.get("around") and me is not None:
            pos = self.q(
                f"SELECT COUNT(*) FROM accounts WHERE {filter_sql} AND ({col}>? OR ({col}=? AND id<?))",
                (me[col], me[col], me["id"]),
            ).fetchone()[0]
            start = max(0, pos - mx // 2)

        rows = self.q(
            f"SELECT id, name, {col} AS v, best_fighter FROM accounts WHERE {filter_sql} {order} LIMIT ? OFFSET ?",
            (mx, start),
        ).fetchall()
        board = [
            {
                "PlayFabId": r["id"],
                "DisplayName": r["name"],
                "StatValue": int(round(r["v"])),
                "BestFighter": r["best_fighter"],
                "Position": start + i,
            }
            for i, r in enumerate(rows)
        ]
        return {"Leaderboard": board}

    v2_auth_device = auth_device
    v2_auth_recover = auth_recover
    v2_me = me_v2

    def _build_rating_explanation(self, won, rated, status, expected, k, change, before, after, reason_codes):
        if status == "voided":
            return {
                "summary": "Fight removed by an admin: rating returned.",
                "details": ["Fight removed by an admin: rating returned."],
            }
        if not rated:
            return {
                "summary": "CPU stand-in or unrated fight: no rating change.",
                "details": ["CPU stand-in: no rating change."],
            }

        details = []
        if expected is not None:
            pct = int(round(expected * 100))
            details.append(f"You had a {pct}% chance to win based on rating gap.")

        sign = "+" if change > 0 else ""
        if won:
            details.append(f"You won: rating {sign}{change} (from {round(before, 1)} to {round(after, 1)} with K={k}).")
        else:
            details.append(f"You lost: rating {sign}{change} (from {round(before, 1)} to {round(after, 1)} with K={k}).")

        code_descriptions = {
            "floor": "Your rating can't go below 0.",
            "defender_cap": "Daily defence loss cap reached.",
            "voided": "Fight removed by an admin: rating returned.",
            "admin": "Adjusted by an admin.",
            "upset_win": "Beat a player rated 150+ above you: big gain.",
            "expected_win": "Beat a lower-rated player: small gain.",
            "upset_loss": "Lost to a player rated 150+ below you: big loss.",
            "expected_loss": "Lost to a higher-rated player: small loss.",
            "placement": "Placement fight: changes count double.",
            "season_reset": "New season: rating reset.",
            "unrated_cpu": "CPU stand-in: no rating change.",
        }
        for rc in reason_codes:
            if rc in code_descriptions:
                details.append(code_descriptions[rc])

        return {
            "summary": " ".join(details),
            "details": details,
        }

    def history_v2(self, body=None, auth=None):
        caller = self.auth_history(auth)
        if not isinstance(body, dict):
            body = {}
        mode = body.get("mode")
        before = body.get("before")
        raw_limit = body.get("limit", 50)
        try:
            limit = int(raw_limit)
        except (ValueError, TypeError):
            limit = 50
        limit = max(1, min(limit, 50))

        cid = caller["id"]
        where = ["(f.attacker = ? OR f.defender = ?)"]
        args = [cid, cid]

        if mode:
            m = str(mode).strip().lower()
            if m == "dojo":
                where.append("f.mode = 'dojo'")
            elif m in ("dojo_attack", "attack"):
                where.append("f.mode = 'dojo' AND f.attacker = ?")
                args.append(cid)
            elif m in ("dojo_defence", "dojo_defense", "defence", "defense"):
                where.append("f.mode = 'dojo' AND f.defender = ?")
                args.append(cid)
            elif m == "vs":
                where.append("f.mode = 'vs'")
            elif m != "all":
                where.append("f.mode = ?")
                args.append(m)

        if before is not None:
            try:
                b_val = float(before)
                if b_val > 1000000000:
                    where.append("COALESCE(f.ended, f.started) < ?")
                    args.append(b_val)
                else:
                    where.append("f.id < ?")
                    args.append(int(b_val))
            except (ValueError, TypeError):
                pass

        where_sql = " AND ".join(where)
        query_sql = f"""
            SELECT f.*
            FROM fights f
            WHERE {where_sql}
            ORDER BY COALESCE(f.ended, f.started) DESC, f.id DESC
            LIMIT ?
        """
        args.append(limit)
        rows = self.q(query_sql, args).fetchall()

        fights = []
        for r in rows:
            fid = r["id"]
            is_atk = (r["attacker"] == cid)
            opp_id = r["defender"] if is_atk else r["attacker"]
            opp_name = r["defender_name"] if is_atk else r["attacker_name"]

            ra = r["rounds_a"] if r["rounds_a"] is not None else 0
            rd = r["rounds_d"] if r["rounds_d"] is not None else 0
            score = f"{ra}-{rd}" if is_atk else f"{rd}-{ra}"

            won = (r["winner"] == cid) if r["winner"] else (ra > rd if is_atk else rd > ra)
            if r["winner"] is None and ra == rd:
                res_str = "DRAW"
            else:
                res_str = "WIN" if won else "LOSS"

            re = self.q(
                "SELECT * FROM rating_events WHERE player=? AND fight_id=? ORDER BY id DESC LIMIT 1",
                (cid, fid),
            ).fetchone()

            r_change = 0.0
            r_before = None
            r_after = None
            r_codes = []
            if re is not None:
                r_before = re["before"]
                r_after = re["after"]
                r_change = round(r_after - r_before, 1)
                if re["reason_codes"]:
                    try:
                        r_codes = json.loads(re["reason_codes"])
                    except Exception:
                        r_codes = [re["reason_codes"]]

            rounds_count = self.q("SELECT COUNT(*) FROM fight_rounds WHERE fight_id=?", (fid,)).fetchone()[0]
            is_basic = (rounds_count == 0)

            opp_team = None
            if is_atk and r["defender_team"]:
                try:
                    opp_team = json.loads(r["defender_team"])
                except Exception:
                    opp_team = None
            elif not is_atk and r["attacker_team"]:
                try:
                    opp_team = json.loads(r["attacker_team"])
                except Exception:
                    opp_team = None

            is_voided = (r["status"] == "voided")
            is_unrated = (not r["rated"] or is_voided)

            fights.append({
                "fight_id": fid,
                "mode": r["mode"],
                "role": "attacker" if is_atk else "defender",
                "is_attacker": is_atk,
                "opponent_id": opp_id,
                "opponent_name": opp_name or "Unknown",
                "result": res_str,
                "win": won,
                "score": score,
                "rounds_a": ra,
                "rounds_d": rd,
                "started": r["started"],
                "ended": r["ended"],
                "status": r["status"],
                "rated": bool(r["rated"]),
                "rating_change": r_change,
                "rating_before": r_before,
                "rating_after": r_after,
                "reason_codes": r_codes,
                "is_basic": is_basic,
                "is_voided": is_voided,
                "is_unrated": is_unrated,
                "opponent_team": opp_team,
            })

        next_cursor = None
        if len(rows) == limit:
            last = rows[-1]
            next_cursor = last["ended"] if last["ended"] is not None else last["started"]

        return {
            "ok": True,
            "fights": fights,
            "next_cursor": next_cursor,
            "player": {
                "id": caller["id"],
                "name": caller["name"],
                "player_no": caller["player_no"],
                "rating": round(caller["rating"], 1),
                "atk_wins": caller["atk_wins"],
                "atk_fights": caller["atk_fights"],
                "def_wins": caller["def_wins"],
                "def_fights": caller["def_fights"],
            },
        }

    def history_fight_v2(self, body=None, auth=None):
        caller = self.auth_history(auth)
        if not isinstance(body, dict):
            raise ApiError(400, "missing request body")
        raw_fid = body.get("fight_id")
        if raw_fid is None:
            raise ApiError(400, "missing fight_id")
        try:
            fid = int(raw_fid)
        except (ValueError, TypeError):
            raise ApiError(400, "invalid fight_id")

        fight = self.q("SELECT * FROM fights WHERE id=?", (fid,)).fetchone()
        if fight is None:
            raise ApiError(404, "fight not found")

        cid = caller["id"]
        if fight["attacker"] != cid and fight["defender"] != cid:
            raise ApiError(404, "fight not found")

        is_atk = (fight["attacker"] == cid)
        opp_id = fight["defender"] if is_atk else fight["attacker"]
        opp_time_name = fight["defender_name"] if is_atk else fight["attacker_name"]

        opp_acc = self.q("SELECT name FROM accounts WHERE id=?", (opp_id,)).fetchone()
        if opp_acc is None:
            opp_acc = self.q("SELECT name FROM players WHERE id=?", (opp_id,)).fetchone()
        opp_current_name = opp_acc["name"] if opp_acc else opp_time_name

        ra = fight["rounds_a"] if fight["rounds_a"] is not None else 0
        rd = fight["rounds_d"] if fight["rounds_d"] is not None else 0
        won = (fight["winner"] == cid) if fight["winner"] else (ra > rd if is_atk else rd > ra)
        score = f"{ra}-{rd}" if is_atk else f"{rd}-{ra}"

        round_rows = self.q(
            "SELECT round_no, winner, damage, created FROM fight_rounds WHERE fight_id=? ORDER BY round_no ASC",
            (fid,),
        ).fetchall()
        rounds = [dict(r) for r in round_rows]

        re = self.q(
            "SELECT * FROM rating_events WHERE player=? AND fight_id=? ORDER BY id DESC LIMIT 1",
            (cid, fid),
        ).fetchone()

        re_opp = self.q(
            "SELECT * FROM rating_events WHERE player=? AND fight_id=? ORDER BY id DESC LIMIT 1",
            (opp_id, fid),
        ).fetchone()

        r_change = 0.0
        r_before = None
        r_after = None
        r_expected = None
        r_k = None
        r_codes = []
        r_version = None

        if re is not None:
            r_before = re["before"]
            r_after = re["after"]
            r_change = round(r_after - r_before, 1)
            r_expected = re["expected"]
            r_k = re["k"]
            r_version = re["rule_version"]
            if re["reason_codes"]:
                try:
                    r_codes = json.loads(re["reason_codes"])
                except Exception:
                    r_codes = [re["reason_codes"]]

        explanation = self._build_rating_explanation(
            won=won,
            rated=bool(fight["rated"]),
            status=fight["status"],
            expected=r_expected,
            k=r_k,
            change=r_change,
            before=r_before,
            after=r_after,
            reason_codes=r_codes,
        )

        atk_team = None
        if fight["attacker_team"]:
            try:
                atk_team = json.loads(fight["attacker_team"])
            except Exception:
                atk_team = None
        def_team = None
        if fight["defender_team"]:
            try:
                def_team = json.loads(fight["defender_team"])
            except Exception:
                def_team = None

        return {
            "ok": True,
            "fight": {
                "id": fid,
                "mode": fight["mode"],
                "attacker": fight["attacker"],
                "defender": fight["defender"],
                "attacker_name": fight["attacker_name"],
                "defender_name": fight["defender_name"],
                "opponent_id": opp_id,
                "opponent_name": opp_time_name or "Unknown",
                "opponent_current_name": opp_current_name or opp_time_name or "Unknown",
                "is_attacker": is_atk,
                "role": "attacker" if is_atk else "defender",
                "winner": fight["winner"],
                "result": "WIN" if won else ("LOSS" if fight["winner"] else "DRAW"),
                "win": won,
                "score": score,
                "rounds_a": ra,
                "rounds_d": rd,
                "started": fight["started"],
                "ended": fight["ended"],
                "duration_s": fight["duration_s"],
                "damage": fight["damage"],
                "rated": bool(fight["rated"]),
                "status": fight["status"],
                "is_voided": (fight["status"] == "voided"),
                "is_unrated": (not fight["rated"] or fight["status"] == "voided"),
                "is_basic": (len(rounds) == 0),
                "attacker_team": atk_team,
                "defender_team": def_team,
            },
            "rounds": rounds,
            "rating": {
                "before": r_before,
                "after": r_after,
                "change": r_change,
                "expected": r_expected,
                "k": r_k,
                "reason_codes": r_codes,
                "rule_version": r_version,
                "opponent_before": re_opp["before"] if re_opp else None,
                "opponent_after": re_opp["after"] if re_opp else None,
                "opponent_change": round(re_opp["after"] - re_opp["before"], 1) if re_opp else None,
            },
            "explanation": explanation,
            "is_basic": (len(rounds) == 0),
        }

    def history_away_v2(self, body=None, auth=None):
        caller = self.auth_history(auth)
        cid = caller["id"]
        t = now()
        since = caller["last_away_check"] or 0.0

        defences = self.q(
            """
            SELECT * FROM fights
            WHERE defender = ? AND (COALESCE(ended, started) > ?)
            ORDER BY COALESCE(ended, started) DESC
            """,
            (cid, since),
        ).fetchall()

        total = len(defences)
        wins = sum(1 for d in defences if d["winner"] == cid or (d["rounds_d"] or 0) > (d["rounds_a"] or 0))
        losses = total - wins

        r_row = self.q(
            """
            SELECT COALESCE(SUM(re.after - re.before), 0.0)
            FROM rating_events re
            JOIN fights f ON re.fight_id = f.id
            WHERE re.player = ? AND f.defender = ? AND (COALESCE(f.ended, f.started) > ?)
            """,
            (cid, cid, since),
        ).fetchone()
        net_change = round(r_row[0], 1) if r_row else 0.0

        self.q("UPDATE accounts SET last_away_check=? WHERE id=?", (t, cid))

        return {
            "ok": True,
            "total": total,
            "wins": wins,
            "losses": losses,
            "net_rating_change": net_change,
            "since": since,
            "checked_at": t,
        }

    def history_report_v2(self, body=None, auth=None):
        caller = self.auth_history(auth)
        if not isinstance(body, dict):
            raise ApiError(400, "missing request body")
        raw_fid = body.get("fight_id")
        if raw_fid is None:
            raise ApiError(400, "missing fight_id")
        try:
            fid = int(raw_fid)
        except (ValueError, TypeError):
            raise ApiError(400, "invalid fight_id")

        fight = self.q("SELECT * FROM fights WHERE id=?", (fid,)).fetchone()
        if fight is None:
            raise ApiError(404, "fight not found")

        cid = caller["id"]
        if fight["attacker"] != cid and fight["defender"] != cid:
            raise ApiError(403, "cannot report a fight you were not in")

        t = now()
        day_start = (int(t) // 86400) * 86400

        reports_today = self.q(
            """
            SELECT COUNT(*) FROM flags
            WHERE kind='player_report' AND at >= ?
              AND (json_extract(detail, '$.reported_by') = ? OR account_id = ?)
            """,
            (day_start, cid, cid),
        ).fetchone()[0]

        if reports_today >= 5:
            raise ApiError(429, "daily report limit reached (max 5 per day)")

        reason = str(body.get("reason", "player report")).strip()[:200]
        if not reason:
            reason = "player report"

        opp_id = fight["defender"] if cid == fight["attacker"] else fight["attacker"]
        detail = {
            "fight_id": fid,
            "reason": reason,
            "reported_by": cid,
            "reporter_name": caller["name"],
        }
        self.write_flag(opp_id, "player_report", detail)

        return {"ok": True, "fight_id": fid}

    def history_rating_v2(self, body=None, auth=None):
        caller = self.auth_history(auth)
        if not isinstance(body, dict):
            body = {}
        raw_days = body.get("days", 30)
        try:
            days = int(raw_days)
        except (ValueError, TypeError):
            days = 30
        if days <= 0:
            days = 30

        t = now()
        cutoff = t - (days * 86400)
        events = self.q(
            """
            SELECT fight_id, before, after, created
            FROM rating_events
            WHERE player = ? AND created >= ?
            ORDER BY created ASC, id ASC
            """,
            (caller["id"], cutoff),
        ).fetchall()

        points = [
            {
                "fight_id": e["fight_id"],
                "rating": round(e["after"], 1),
                "before": round(e["before"], 1),
                "delta": round(e["after"] - e["before"], 1),
                "at": e["created"],
            }
            for e in events
        ]

        return {
            "ok": True,
            "points": points,
            "current": round(caller["rating"], 1),
            "days": days,
        }

    def history_token_v2(self, body=None, auth=None):
        # A page token must not mint new page tokens, or the 10-minute limit means nothing.
        caller = self.auth_v2(auth)
        raw_tok = secrets.token_urlsafe(32)
        tok_hash = hashlib.sha256(raw_tok.encode("utf-8")).hexdigest()
        t = now()
        expires = t + 600.0  # 10 minutes
        self.q("DELETE FROM page_tokens WHERE expires < ?", (t,))
        self.q(
            "INSERT INTO page_tokens (token_hash, account_id, created, expires) VALUES (?, ?, ?, ?)",
            (tok_hash, caller["id"], t, expires),
        )
        return {"ok": True, "token": raw_tok, "expires": expires, "ttl": 600}

    def admin_fight_detail(self, fight_id):
        if fight_id is None:
            raise ApiError(400, "missing fight_id")
        try:
            fid = int(fight_id)
        except (ValueError, TypeError):
            raise ApiError(400, "invalid fight_id")

        fight = self.q("SELECT * FROM fights WHERE id=?", (fid,)).fetchone()
        if fight is None:
            raise ApiError(404, "fight not found")

        round_rows = self.q(
            "SELECT round_no, winner, damage, created FROM fight_rounds WHERE fight_id=? ORDER BY round_no ASC",
            (fid,),
        ).fetchall()

        rating_rows = self.q(
            "SELECT * FROM rating_events WHERE fight_id=? ORDER BY id ASC",
            (fid,),
        ).fetchall()

        events = []
        for re in rating_rows:
            codes = []
            if re["reason_codes"]:
                try:
                    codes = json.loads(re["reason_codes"])
                except Exception:
                    codes = [re["reason_codes"]]
            events.append({
                "player": re["player"],
                "before": re["before"],
                "after": re["after"],
                "delta": round(re["after"] - re["before"], 1),
                "expected": re["expected"],
                "k": re["k"],
                "reason_codes": codes,
                "rule_version": re["rule_version"],
                "created": re["created"],
            })

        atk_team = None
        if fight["attacker_team"]:
            try:
                atk_team = json.loads(fight["attacker_team"])
            except Exception:
                atk_team = None
        def_team = None
        if fight["defender_team"]:
            try:
                def_team = json.loads(fight["defender_team"])
            except Exception:
                def_team = None

        return {
            "ok": True,
            "fight": dict(fight),
            "rounds": [dict(r) for r in round_rows],
            "rating_events": events,
            "attacker_team": atk_team,
            "defender_team": def_team,
        }

    # ---- online vs match helpers ---------------------------------------
    def create_vs_match(self, host_no, guest_no, room, started_at):
        cur = self.db.cursor()
        cur.execute(
            """
            INSERT INTO vs_matches (host_no, guest_no, room, started_at, status)
            VALUES (?, ?, ?, ?, 'live')
            """,
            (host_no, guest_no, room, started_at),
        )
        return cur.lastrowid

    def record_vs_match_drop_or_end(self, match_id, dropping_conn, peer_conn, host_frames=None, guest_frames=None):
        t = now()
        row = self.q("SELECT * FROM vs_matches WHERE id=?", (match_id,)).fetchone()
        if row is None:
            return

        ended_at = row["ended_at"]
        if ended_at is None:
            ended_at = t

        other_connected = peer_conn is not None and getattr(peer_conn, "alive", False)

        dropping_side = getattr(dropping_conn, "side", None)
        has_reported = False
        if dropping_side == "host":
            has_reported = row["host_report"] is not None
        elif dropping_side == "guest":
            has_reported = row["guest_report"] is not None
        else:
            p_no = getattr(dropping_conn, "player_no", None)
            if row["host_no"] is not None and p_no == row["host_no"]:
                has_reported = row["host_report"] is not None
            elif row["guest_no"] is not None and p_no == row["guest_no"]:
                has_reported = row["guest_report"] is not None

        dropped_no = row["dropped_no"]
        if other_connected and not has_reported and dropped_no is None:
            dropped_no = getattr(dropping_conn, "player_no", None)

        self.q(
            """
            UPDATE vs_matches
            SET ended_at=?, dropped_no=?,
                host_frames=COALESCE(?, host_frames),
                guest_frames=COALESCE(?, guest_frames)
            WHERE id=?
            """,
            (ended_at, dropped_no, host_frames, guest_frames, match_id),
        )

    def record_vs_match_frames(self, match_id, host_frames, guest_frames):
        self.q(
            """
            UPDATE vs_matches
            SET host_frames=COALESCE(?, host_frames),
                guest_frames=COALESCE(?, guest_frames)
            WHERE id=?
            """,
            (host_frames, guest_frames, match_id),
        )

    def is_vs_match_fought(self, host_frames, guest_frames):
        return is_vs_match_fought(host_frames, guest_frames)

    def berlin_day_range(self, ts):
        tz = cup_time.get_berlin_tz()
        dt_utc = datetime.datetime.fromtimestamp(ts, datetime.timezone.utc)
        dt_berlin = dt_utc.astimezone(tz)
        start_berlin = datetime.datetime(dt_berlin.year, dt_berlin.month, dt_berlin.day, 0, 0, 0, tzinfo=tz)
        end_berlin = start_berlin + datetime.timedelta(days=1)
        return start_berlin.timestamp(), end_berlin.timestamp()

    def get_vs_rated_pair_count_today(self, p1, p2, ts):
        day_start, day_end = self.berlin_day_range(ts)
        return self.q(
            """
            SELECT COUNT(*) FROM vs_matches
            WHERE status = 'rated'
              AND ((host_no = ? AND guest_no = ?) OR (host_no = ? AND guest_no = ?))
              AND started_at >= ? AND started_at < ?
            """,
            (p1, p2, p2, p1, day_start, day_end),
        ).fetchone()[0]

    def _apply_vs_rating_change(self, match_id, winner_no, loser_no, host_is_winner, t):
        w_acc = self.q("SELECT * FROM accounts WHERE player_no=?", (winner_no,)).fetchone()
        l_acc = self.q("SELECT * FROM accounts WHERE player_no=?", (loser_no,)).fetchone()
        if not w_acc or not l_acc:
            return None, None, None, None
        rw = float(w_acc["vs_rating"])
        rl = float(l_acc["vs_rating"])
        ew = 1.0 / (1.0 + math.pow(10, (rl - rw) / 400.0))
        delta = 24.0 * (1.0 - ew)
        new_rw = rw + delta
        new_rl = max(0.0, rl - delta)

        self.q("UPDATE accounts SET vs_rating=?, vs_wins=vs_wins+1 WHERE player_no=?", (new_rw, winner_no))
        self.q("UPDATE accounts SET vs_rating=?, vs_losses=vs_losses+1 WHERE player_no=?", (new_rl, loser_no))

        self.q(
            "INSERT INTO vs_rating_events (match_id, player_no, before, after, created) VALUES (?, ?, ?, ?, ?)",
            (match_id, winner_no, rw, new_rw, t),
        )
        self.q(
            "INSERT INTO vs_rating_events (match_id, player_no, before, after, created) VALUES (?, ?, ?, ?, ?)",
            (match_id, loser_no, rl, new_rl, t),
        )
        if host_is_winner:
            return rw, new_rw, rl, new_rl
        else:
            return rl, new_rl, rw, new_rw

    def vs_result(self, body, auth=None):
        caller = self.auth_v2(auth)
        t = now()

        self.q("DELETE FROM idempotency WHERE at < ?", (t - 86400,))

        if not isinstance(body, dict):
            raise ApiError(400, "invalid body")

        idem = body.get("idem")
        if idem is not None:
            idem_key = str(idem)
            cached = self.q(
                "SELECT response FROM idempotency WHERE account_id=? AND key=?",
                (caller["id"], idem_key),
            ).fetchone()
            if cached is not None:
                return json.loads(cached["response"])

        match_id = body.get("match_id")
        if match_id is None:
            raise ApiError(400, "missing match_id")
        try:
            match_id = int(match_id)
        except (ValueError, TypeError):
            raise ApiError(400, "invalid match_id")

        m = self.q("SELECT * FROM vs_matches WHERE id=?", (match_id,)).fetchone()
        if m is None:
            raise ApiError(404, "match not found")

        if t > m["started_at"] + 25 * 60:
            raise ApiError(410, "match expired")

        p_no = caller["player_no"]
        is_host = (m["host_no"] is not None and m["host_no"] == p_no)
        is_guest = (m["guest_no"] is not None and m["guest_no"] == p_no)
        if not is_host and not is_guest:
            raise ApiError(403, "not a player of this match")

        if m["status"] != "live":
            raise ApiError(409, "match already closed")

        won = body.get("won")
        if not isinstance(won, bool):
            raise ApiError(400, "won must be boolean")

        my_hp = body.get("my_hp")
        opp_hp = body.get("opp_hp")
        rounds_won = body.get("rounds_won")
        rounds_lost = body.get("rounds_lost")

        for name, val, mn, mx in [
            ("my_hp", my_hp, 0, 100000),
            ("opp_hp", opp_hp, 0, 100000),
            ("rounds_won", rounds_won, 0, 5),
            ("rounds_lost", rounds_lost, 0, 5),
        ]:
            if val is None or not isinstance(val, int) or isinstance(val, bool):
                raise ApiError(400, f"invalid {name}")
            if val < mn or val > mx:
                raise ApiError(400, f"{name} out of range")

        report_data = {
            "won": won,
            "my_hp": my_hp,
            "opp_hp": opp_hp,
            "rounds_won": rounds_won,
            "rounds_lost": rounds_lost,
        }
        report_json = json.dumps(report_data)

        if is_host and is_guest:
            if m["host_report"] is None:
                side = "host"
            elif m["guest_report"] is None:
                side = "guest"
            else:
                raise ApiError(409, "already reported")
        elif is_host:
            if m["host_report"] is not None:
                raise ApiError(409, "already reported")
            side = "host"
        else:
            if m["guest_report"] is not None:
                raise ApiError(409, "already reported")
            side = "guest"

        if side == "host":
            self.q("UPDATE vs_matches SET host_report=? WHERE id=?", (report_json, match_id))
            host_rep = report_data
            guest_rep = json.loads(m["guest_report"]) if m["guest_report"] else None
        else:
            self.q("UPDATE vs_matches SET guest_report=? WHERE id=?", (report_json, match_id))
            guest_rep = report_data
            host_rep = json.loads(m["host_report"]) if m["host_report"] else None

        m = self.q("SELECT * FROM vs_matches WHERE id=?", (match_id,)).fetchone()
        new_status = m["status"]

        if host_rep is not None and guest_rep is not None:
            one_won = (host_rep["won"] != guest_rep["won"])
            rounds_match = (
                host_rep["rounds_won"] == guest_rep["rounds_lost"] and
                guest_rep["rounds_won"] == host_rep["rounds_lost"]
            )
            agree = one_won and rounds_match

            if agree:
                winner_no = m["host_no"] if host_rep["won"] else m["guest_no"]
                loser_no = m["guest_no"] if host_rep["won"] else m["host_no"]

                if m["host_no"] is not None and m["guest_no"] is not None and m["host_no"] != m["guest_no"]:
                    pair_count = self.get_vs_rated_pair_count_today(m["host_no"], m["guest_no"], m["started_at"])
                    if pair_count < 5:
                        new_status = "rated"
                        h_before, h_after, g_before, g_after = self._apply_vs_rating_change(
                            match_id, winner_no, loser_no, m["host_no"] == winner_no, t
                        )
                        self.q(
                            """
                            UPDATE vs_matches
                            SET status='rated', winner_no=?, host_rating_before=?, host_rating_after=?,
                                guest_rating_before=?, guest_rating_after=?
                            WHERE id=?
                            """,
                            (winner_no, h_before, h_after, g_before, g_after, match_id),
                        )
                    else:
                        new_status = "unrated"
                        self.q("UPDATE vs_matches SET status='unrated', winner_no=? WHERE id=?", (winner_no, match_id))
                else:
                    new_status = "unrated"
                    self.q("UPDATE vs_matches SET status='unrated', winner_no=? WHERE id=?", (winner_no, match_id))
            else:
                new_status = "disputed"
                self.q("UPDATE vs_matches SET status='disputed' WHERE id=?", (match_id,))
                h_acc = self.q("SELECT id FROM accounts WHERE player_no=?", (m["host_no"],)).fetchone() if m["host_no"] else None
                if h_acc:
                    self.write_flag(h_acc["id"], "vs_dispute", {"match_id": match_id})
                g_acc = self.q("SELECT id FROM accounts WHERE player_no=?", (m["guest_no"],)).fetchone() if m["guest_no"] else None
                if g_acc and (not h_acc or g_acc["id"] != h_acc["id"]):
                    self.write_flag(g_acc["id"], "vs_dispute", {"match_id": match_id})
                self.last_closed_vs_matches = [match_id]
                err = ApiError(409, "disputed match", keep=True)
                err.closed_match_ids = [match_id]
                raise err

        out = {"ok": True, "match_id": match_id, "status": new_status}
        if new_status != "live":
            out["closed_match_ids"] = [match_id]
            self.last_closed_vs_matches = [match_id]
        if idem is not None:
            cache_out = {"ok": True, "match_id": match_id, "status": new_status}
            self.q(
                "INSERT OR REPLACE INTO idempotency (account_id, key, response, at) VALUES (?, ?, ?, ?)",
                (caller["id"], str(idem), json.dumps(cache_out), t),
            )
        return out

    def sweep_vs_matches(self, now_ts=None, return_ids=False):
        t = now() if now_ts is None else now_ts
        rows = self.q("SELECT * FROM vs_matches WHERE status = 'live'").fetchall()
        closed_ids = []
        for m in rows:
            mid = m["id"]
            should_close = False
            if m["ended_at"] is not None and t >= m["ended_at"] + 120:
                should_close = True
            elif m["ended_at"] is None and t >= m["started_at"] + 1200:
                should_close = True

            if not should_close:
                continue

            has_host = m["host_report"] is not None
            has_guest = m["guest_report"] is not None

            if has_host and not has_guest:
                reporter_no = m["host_no"]
                non_reporter_no = m["guest_no"]
                reporter_is_host = True
            elif has_guest and not has_host:
                reporter_no = m["guest_no"]
                non_reporter_no = m["host_no"]
                reporter_is_host = False
            else:
                reporter_no = None
                non_reporter_no = None

            if reporter_no is not None and non_reporter_no is not None and m["dropped_no"] is not None and m["dropped_no"] == non_reporter_no:
                if m["host_no"] is not None and m["guest_no"] is not None and m["host_no"] != m["guest_no"]:
                    pair_count = self.get_vs_rated_pair_count_today(m["host_no"], m["guest_no"], m["started_at"])
                    if pair_count < 5:
                        h_before, h_after, g_before, g_after = self._apply_vs_rating_change(
                            mid, reporter_no, non_reporter_no, reporter_is_host, t
                        )
                        self.q("UPDATE accounts SET vs_quits=vs_quits+1 WHERE player_no=?", (non_reporter_no,))
                        self.q(
                            """
                            UPDATE vs_matches
                            SET status='rated', winner_no=?, host_rating_before=?, host_rating_after=?,
                                guest_rating_before=?, guest_rating_after=?
                            WHERE id=?
                            """,
                            (reporter_no, h_before, h_after, g_before, g_after, mid),
                        )
                    else:
                        self.q("UPDATE accounts SET vs_quits=vs_quits+1 WHERE player_no=?", (non_reporter_no,))
                        self.q("UPDATE vs_matches SET status='unrated', winner_no=? WHERE id=?", (reporter_no, mid))
                else:
                    if non_reporter_no is not None:
                        self.q("UPDATE accounts SET vs_quits=vs_quits+1 WHERE player_no=?", (non_reporter_no,))
                    self.q("UPDATE vs_matches SET status='unrated', winner_no=? WHERE id=?", (reporter_no, mid))
            else:
                self.q("UPDATE vs_matches SET status='no_contest' WHERE id=?", (mid,))
                dropper_no = m["dropped_no"]
                if dropper_no is not None:
                    is_fought = is_vs_match_fought(m["host_frames"], m["guest_frames"])
                    dropper_reported = False
                    if dropper_no == m["host_no"]:
                        dropper_reported = (m["host_report"] is not None)
                    elif dropper_no == m["guest_no"]:
                        dropper_reported = (m["guest_report"] is not None)

                    if is_fought and not dropper_reported:
                        self.q("UPDATE accounts SET vs_quits=vs_quits+1 WHERE player_no=?", (dropper_no,))
                        d_acc = self.q("SELECT id FROM accounts WHERE player_no=?", (dropper_no,)).fetchone()
                        if d_acc:
                            self.write_flag(d_acc["id"], "vs_quit", {"match_id": mid})
                            self._check_vs_quits_flag(d_acc["id"], t)

            closed_ids.append(mid)

        self.last_closed_vs_matches = closed_ids
        if return_ids:
            return closed_ids
        return SweepResult(len(closed_ids), closed_ids)

    def vs_leaderboard(self, body=None, auth=None):
        rows = self.q(
            """
            SELECT player_no, name, vs_rating, vs_wins, vs_losses, vs_quits
            FROM accounts
            WHERE (vs_wins + vs_losses) >= 3 AND status != 'banned'
            ORDER BY vs_rating DESC, player_no ASC
            LIMIT 100
            """
        ).fetchall()
        top = [
            {
                "rank": idx + 1,
                "player_no": r["player_no"],
                "name": self.get_player_display_name(r["player_no"], r["name"]),
                "vs_rating": r["vs_rating"],
                "vs_wins": r["vs_wins"],
                "vs_losses": r["vs_losses"],
                "vs_quits": r["vs_quits"],
            }
            for idx, r in enumerate(rows)
        ]
        return {"ok": True, "top": top, "leaderboard": top}

    def vs_history(self, body=None, auth=None):
        if auth is None and isinstance(body, str):
            auth = body
        acc = self.auth_v2(auth)
        p_no = acc["player_no"]
        matches = self.q(
            """
            SELECT * FROM vs_matches
            WHERE host_no = ? OR guest_no = ?
            ORDER BY started_at DESC, id DESC
            LIMIT 20
            """,
            (p_no, p_no),
        ).fetchall()

        history = []
        for m in matches:
            is_host = (m["host_no"] == p_no)
            opp_no = m["guest_no"] if is_host else m["host_no"]
            opp_name = None
            if opp_no is not None:
                opp_acc = self.q("SELECT name FROM accounts WHERE player_no=?", (opp_no,)).fetchone()
                if opp_acc:
                    opp_name = self.get_player_display_name(opp_no, opp_acc["name"])
                else:
                    opp_name = f"#{opp_no}"
            else:
                opp_name = "Unauthenticated"

            if m["status"] == "rated":
                result = "win" if m["winner_no"] == p_no else "loss"
            else:
                result = m["status"]

            if is_host:
                before = m["host_rating_before"]
                after = m["host_rating_after"]
            else:
                before = m["guest_rating_before"]
                after = m["guest_rating_after"]

            rating_change = (after - before) if (before is not None and after is not None) else 0.0

            dt = datetime.datetime.fromtimestamp(m["started_at"], datetime.timezone.utc)
            iso_date = dt.isoformat()

            item = {
                "id": m["id"],
                "match_id": m["id"],
                "opponent_no": opp_no,
                "opponent_name": opp_name,
                "opponent": opp_name,
                "result": result,
                "rating_change": rating_change,
                "date": iso_date,
                "started_at": m["started_at"],
                "status": m["status"],
            }
            history.append(item)

        return {"ok": True, "matches": history, "history": history}

    def admin_vs_matches(self):
        matches = self.q(
            "SELECT * FROM vs_matches ORDER BY id DESC LIMIT 50"
        ).fetchall()
        out = []
        for m in matches:
            h_acc = self.q("SELECT name FROM accounts WHERE player_no=?", (m["host_no"],)).fetchone() if m["host_no"] else None
            g_acc = self.q("SELECT name FROM accounts WHERE player_no=?", (m["guest_no"],)).fetchone() if m["guest_no"] else None
            h_name = self.get_player_display_name(m["host_no"], h_acc["name"]) if h_acc else (f"#{m['host_no']}" if m["host_no"] else "Unauth")
            g_name = self.get_player_display_name(m["guest_no"], g_acc["name"]) if g_acc else (f"#{m['guest_no']}" if m["guest_no"] else "Unauth")

            fl = self.q(
                "SELECT 1 FROM flags WHERE kind='vs_dispute' AND detail = ?",
                (json.dumps({"match_id": m["id"]}),),
            ).fetchone()
            dispute_flag = bool(fl or m["status"] == "disputed")

            h_frames = m["host_frames"]
            g_frames = m["guest_frames"]
            fl_quit = self.q(
                "SELECT 1 FROM flags WHERE kind='vs_quit' AND detail = ?",
                (json.dumps({"match_id": m["id"]}),),
            ).fetchone()
            is_quit = bool(fl_quit or (m["status"] == "no_contest" and m["dropped_no"] is not None and is_vs_match_fought(h_frames, g_frames)))

            h_chg = (m["host_rating_after"] - m["host_rating_before"]) if (m["host_rating_after"] is not None and m["host_rating_before"] is not None) else None
            g_chg = (m["guest_rating_after"] - m["guest_rating_before"]) if (m["guest_rating_after"] is not None and m["guest_rating_before"] is not None) else None

            out.append({
                "id": m["id"],
                "host_no": m["host_no"],
                "guest_no": m["guest_no"],
                "host_name": h_name,
                "guest_name": g_name,
                "players": f"{h_name} vs {g_name}",
                "status": m["status"],
                "winner_no": m["winner_no"],
                "winner": m["winner_no"],
                "host_rating_change": h_chg,
                "guest_rating_change": g_chg,
                "rating_changes": {"host": h_chg, "guest": g_chg},
                "dispute_flag": dispute_flag,
                "host_frames": h_frames,
                "guest_frames": g_frames,
                "frames": f"{h_frames} / {g_frames}" if (h_frames is not None and g_frames is not None) else None,
                "quit": is_quit,
                "quit_flag": is_quit,
                "dropped_no": m["dropped_no"],
                "started_at": m["started_at"],
                "ended_at": m["ended_at"],
            })
        return {"ok": True, "matches": out}

    def admin_vs_match_action(self, body, admin="local"):
        if not isinstance(body, dict):
            raise ApiError(400, "invalid body")
        match_id = body.get("match_id")
        action = body.get("action")
        if not match_id or not action:
            raise ApiError(400, "missing match_id or action")
        try:
            match_id = int(match_id)
        except (ValueError, TypeError):
            raise ApiError(400, "invalid match_id")
        m = self.q("SELECT * FROM vs_matches WHERE id=?", (match_id,)).fetchone()
        if m is None:
            raise ApiError(404, "match not found")
        if m["status"] != "disputed":
            raise ApiError(400, "only disputed matches can be modified by admin")

        if action == "no_contest":
            self.q("UPDATE vs_matches SET status='no_contest', winner_no=NULL WHERE id=?", (match_id,))
            self.admin_log("vs_match_no_contest", str(match_id), detail={"match_id": match_id}, admin=admin)
            self.last_closed_vs_matches = [match_id]
            return {"ok": True, "match_id": match_id, "status": "no_contest", "closed_match_ids": [match_id]}
        elif action == "award":
            side = body.get("side")
            winner_no = body.get("winner_no")
            if side == "host" or (winner_no is not None and winner_no == m["host_no"]):
                win_no = m["host_no"]
                lose_no = m["guest_no"]
                win_side = "host"
            elif side == "guest" or (winner_no is not None and winner_no == m["guest_no"]):
                win_no = m["guest_no"]
                lose_no = m["host_no"]
                win_side = "guest"
            else:
                raise ApiError(400, "invalid side or winner_no")

            if win_no is None:
                raise ApiError(400, "cannot award to unauthenticated player")

            h_before = m["host_rating_before"]
            h_after = m["host_rating_after"]
            g_before = m["guest_rating_before"]
            g_after = m["guest_rating_after"]

            t = now()
            if win_no is not None and lose_no is not None and win_no != lose_no:
                h_before, h_after, g_before, g_after = self._apply_vs_rating_change(
                    match_id, win_no, lose_no, win_side == "host", t
                )

            self.q(
                """
                UPDATE vs_matches
                SET status='rated', winner_no=?, host_rating_before=?, host_rating_after=?,
                    guest_rating_before=?, guest_rating_after=?
                WHERE id=?
                """,
                (win_no, h_before, h_after, g_before, g_after, match_id),
            )
            self.admin_log("vs_match_award", str(match_id), detail={"winner_no": win_no, "side": win_side}, admin=admin)
            self.last_closed_vs_matches = [match_id]
            return {"ok": True, "match_id": match_id, "status": "rated", "winner_no": win_no, "closed_match_ids": [match_id]}
        else:
            raise ApiError(400, "unknown action")

    def cleanup_retention(self, days=180, before=None):
        t = now() if before is None else before
        cutoff = t - (days * 86400)
        self.q(
            """
            DELETE FROM fight_rounds
            WHERE fight_id IN (
                SELECT id FROM fights
                WHERE (ended IS NOT NULL AND ended < ?)
                   OR (ended IS NULL AND started < ?)
            )
            """,
            (cutoff, cutoff),
        )
        self.q(
            """
            UPDATE fights
            SET defender_team = NULL, attacker_team = NULL
            WHERE (ended IS NOT NULL AND ended < ?)
               OR (ended IS NULL AND started < ?)
            """,
            (cutoff, cutoff),
        )
        self.q(
            """
            DELETE FROM vs_matches
            WHERE (ended_at IS NOT NULL AND ended_at < ?)
               OR (ended_at IS NULL AND started_at < ?)
            """,
            (cutoff, cutoff),
        )
        # Delete input logs older than 7 days
        if hasattr(self, "db_path") and self.db_path != ":memory:":
            base_dir = os.path.dirname(os.path.abspath(self.db_path))
        else:
            base_dir = os.path.dirname(os.path.abspath(__file__))
        logs_dir = os.path.join(base_dir, "vs_logs")
        if os.path.isdir(logs_dir):
            log_cutoff = t - (7 * 86400)
            for fname in os.listdir(logs_dir):
                if fname.endswith(".log"):
                    fpath = os.path.join(logs_dir, fname)
                    try:
                        if os.path.getmtime(fpath) < log_cutoff:
                            os.remove(fpath)
                    except OSError:
                        pass

    def admin_flags(self, kind=None):
        where = []
        args = []
        if kind:
            k = str(kind).strip()
            if k in ("vs_quits", "excessive_vs_quits"):
                where.append("f.kind IN ('vs_quits', 'excessive_vs_quits')")
            else:
                where.append("f.kind = ?")
                args.append(k)
        where_sql = ("WHERE " + " AND ".join(where)) if where else ""
        rows = self.q(
            f"""
            SELECT f.id, f.account_id, a.player_no, COALESCE(a.name, p.name, '') AS name,
                   a.status AS account_status,
                   f.kind, f.detail, f.at, f.reviewed
            FROM flags f
            LEFT JOIN accounts a ON f.account_id = a.id
            LEFT JOIN players p ON f.account_id = p.id
            {where_sql}
            ORDER BY f.reviewed ASC, f.at DESC, f.id DESC
            """,
            args,
        ).fetchall()
        flags = []
        acc_map = {}
        for r in rows:
            fight_id = None
            if r["detail"]:
                try:
                    dt = json.loads(r["detail"])
                    if isinstance(dt, dict) and "fight_id" in dt:
                        fight_id = int(dt["fight_id"])
                except Exception:
                    pass
            fl_item = {
                "id": r["id"],
                "flag_id": r["id"],
                "account_id": r["account_id"],
                "player_no": r["player_no"],
                "name": r["name"],
                "account_status": r["account_status"] or "ok",
                "kind": r["kind"],
                "detail": r["detail"] or "",
                "fight_id": fight_id,
                "at": r["at"],
                "reviewed": int(r["reviewed"] or 0),
            }
            flags.append(fl_item)

            aid = r["account_id"]
            if aid not in acc_map:
                acc_map[aid] = {
                    "account_id": aid,
                    "player_no": r["player_no"],
                    "name": r["name"],
                    "account_status": r["account_status"] or "ok",
                    "newest_at": r["at"],
                    "count": 0,
                    "unreviewed_count": 0,
                    "flags": [],
                }
            g = acc_map[aid]
            g["count"] += 1
            if not r["reviewed"]:
                g["unreviewed_count"] += 1
            if r["at"] > g["newest_at"]:
                g["newest_at"] = r["at"]
            g["flags"].append(fl_item)

        # Groups ordered by newest flag timestamp first
        grouped = sorted(acc_map.values(), key=lambda g: g["newest_at"], reverse=True)
        # Inside each group, flags sorted newest first
        for g in grouped:
            g["flags"].sort(key=lambda f: (f["at"], f["id"]), reverse=True)

        kinds_rows = self.q("SELECT DISTINCT kind FROM flags ORDER BY kind ASC").fetchall()
        kinds = [kr["kind"] for kr in kinds_rows if kr["kind"]]

        return {
            "ok": True,
            "flags": flags,
            "grouped": grouped,
            "groups": grouped,
            "kinds": kinds,
        }

    def admin_suspicious_pairs(self, days=7, threshold=10, t=None):
        if t is None:
            t = now()
        try:
            n_days = float(days)
            if n_days <= 0:
                n_days = 7.0
        except (ValueError, TypeError):
            n_days = 7.0
        try:
            thresh = int(threshold)
            if thresh < 0:
                thresh = 10
        except (ValueError, TypeError):
            thresh = 10

        cutoff = t - n_days * 86400.0
        rows = self.q(
            """
            SELECT
                CASE WHEN attacker < defender THEN attacker ELSE defender END AS acc1,
                CASE WHEN attacker < defender THEN defender ELSE attacker END AS acc2,
                COUNT(*) AS total_fights,
                SUM(CASE WHEN winner = CASE WHEN attacker < defender THEN attacker ELSE defender END THEN 1 ELSE 0 END) AS acc1_wins,
                SUM(CASE WHEN winner = CASE WHEN attacker < defender THEN defender ELSE attacker END THEN 1 ELSE 0 END) AS acc2_wins
            FROM fights
            WHERE COALESCE(started, ended, 0) >= ?
              AND attacker IS NOT NULL AND defender IS NOT NULL AND attacker != '' AND defender != '' AND attacker != defender
            GROUP BY acc1, acc2
            HAVING total_fights > ?
            ORDER BY total_fights DESC
            """,
            (cutoff, thresh),
        ).fetchall()

        pairs = []
        for r in rows:
            acc1_id = r["acc1"]
            acc2_id = r["acc2"]
            p1 = self.q("SELECT id, player_no, name FROM accounts WHERE id=?", (acc1_id,)).fetchone()
            if not p1:
                p1 = self.q("SELECT id, 0 AS player_no, name FROM players WHERE id=?", (acc1_id,)).fetchone()
            p2 = self.q("SELECT id, player_no, name FROM accounts WHERE id=?", (acc2_id,)).fetchone()
            if not p2:
                p2 = self.q("SELECT id, 0 AS player_no, name FROM players WHERE id=?", (acc2_id,)).fetchone()

            p1_name = p1["name"] if p1 else "Unknown"
            p2_name = p2["name"] if p2 else "Unknown"
            p1_no = p1["player_no"] if p1 else 0
            p2_no = p2["player_no"] if p2 else 0
            p1_num_str = f"#{p1_no:06d}" if p1_no else ""
            p2_num_str = f"#{p2_no:06d}" if p2_no else ""
            w1 = int(r["acc1_wins"] or 0)
            w2 = int(r["acc2_wins"] or 0)
            tot = int(r["total_fights"])

            pairs.append({
                "account1": {
                    "id": acc1_id,
                    "name": p1_name,
                    "player_no": p1_no,
                    "player_number": p1_num_str,
                    "wins": w1,
                },
                "account2": {
                    "id": acc2_id,
                    "name": p2_name,
                    "player_no": p2_no,
                    "player_number": p2_num_str,
                    "wins": w2,
                },
                "acc1": acc1_id,
                "acc2": acc2_id,
                "acc1_name": p1_name,
                "acc2_name": p2_name,
                "acc1_wins": w1,
                "acc2_wins": w2,
                "total_fights": tot,
                "count": tot,
                "fights": tot,
                "win_split": f"{w1} - {w2}",
            })

        return {
            "ok": True,
            "pairs": pairs,
            "days": n_days,
            "threshold": thresh,
            "count": len(pairs),
        }

    def admin_account_bursts(self, t=None):
        if t is None:
            t = now()
        cutoff_7d = t - 7.0 * 86400.0
        total_7d = self.q(
            "SELECT COUNT(*) FROM accounts WHERE created >= ? AND created <= ?",
            (cutoff_7d, t),
        ).fetchone()[0]

        hourly_avg = total_7d / 168.0
        threshold = 3.0 * hourly_avg

        cur_h = (int(t) // 3600) * 3600
        hours = []
        for i in range(24):
            h_start = cur_h - i * 3600
            h_end = h_start + 3600
            cnt = self.q(
                "SELECT COUNT(*) FROM accounts WHERE created >= ? AND created < ?",
                (h_start, h_end),
            ).fetchone()[0]
            is_flagged = bool(threshold > 0 and cnt > threshold)
            h_label = time.strftime("%Y-%m-%d %H:00", time.gmtime(h_start))
            hours.append({
                "hour": h_label,
                "start": h_start,
                "end": h_end,
                "count": cnt,
                "flagged": is_flagged,
            })

        bursts = [h for h in hours if h["flagged"]]
        return {
            "ok": True,
            "hourly_avg": round(hourly_avg, 4),
            "threshold": round(threshold, 4),
            "total_7d": total_7d,
            "hours": hours,
            "bursts": bursts,
        }

    admin_new_account_bursts = admin_account_bursts

    def record_name_change(self, account_id, new_name, t=None):
        if t is None:
            t = now()
        clean = clean_name(new_name)
        acc = self.q("SELECT name FROM accounts WHERE id=?", (account_id,)).fetchone()
        old_name = acc["name"] if acc else None
        if old_name is None:
            p = self.q("SELECT name FROM players WHERE id=?", (account_id,)).fetchone()
            if p:
                old_name = p["name"]
        if old_name and old_name != clean:
            self.q("INSERT INTO name_history (account_id, name, at) VALUES (?, ?, ?)", (account_id, old_name, t))
        self.q("UPDATE accounts SET name=? WHERE id=?", (clean, account_id))
        self.q("UPDATE players SET name=? WHERE id=?", (clean, account_id))

    def admin_search_players(self, q="", page=1, sort="rating", order="desc"):
        q_str = str(q or "").strip()
        where_parts = []
        args = []

        if q_str:
            p_no = None
            if q_str.startswith("#"):
                stripped = q_str.lstrip("#")
                if stripped.isdigit():
                    p_no = int(stripped)
            elif q_str.isdigit():
                p_no = int(q_str)

            login_match = "id IN (SELECT account_id FROM logins WHERE name_key LIKE ?)"
            if p_no is not None:
                where_parts.append(f"(player_no = ? OR LOWER(name) LIKE ? OR id = ? OR {login_match})")
                args.extend([p_no, f"%{q_str.lower()}%", q_str, f"%{q_str.lower()}%"])
            else:
                where_parts.append(f"(LOWER(name) LIKE ? OR id = ? OR {login_match})")
                args.extend([f"%{q_str.lower()}%", q_str, f"%{q_str.lower()}%"])

        where_sql = ("WHERE " + " AND ".join(where_parts)) if where_parts else ""

        sort_col = "rating"
        if sort in ("last_seen", "created", "rating"):
            sort_col = sort
        order_dir = "DESC"
        if str(order).lower() == "asc":
            order_dir = "ASC"
        order_by = f"ORDER BY {sort_col} {order_dir}, id ASC"

        try:
            p = int(page)
            if p < 1:
                p = 1
        except (ValueError, TypeError):
            p = 1

        limit = 50
        offset = (p - 1) * limit

        total = self.q(f"SELECT COUNT(*) FROM accounts {where_sql}", args).fetchone()[0]
        rows = self.q(f"SELECT * FROM accounts {where_sql} {order_by} LIMIT ? OFFSET ?", args + [limit, offset]).fetchall()

        results = []
        for r in rows:
            d = dict(r)
            d.pop("recovery_hash", None)
            d["player_number"] = f"#{d['player_no']:06d}"
            lg = self.q("SELECT name FROM logins WHERE account_id=?", (d["id"],)).fetchone()
            d["login_name"] = lg["name"] if lg else None
            results.append(d)

        pages = math.ceil(total / limit) if total > 0 else 1
        return {
            "ok": True,
            "players": results,
            "accounts": results,
            "results": results,
            "total": total,
            "page": p,
            "per_page": limit,
            "pages": pages,
            "sort": sort_col,
            "order": order_dir.lower(),
        }

    def admin_account(self, account_id):
        if not account_id:
            raise ApiError(400, "missing account id")
        acc_id_str = str(account_id).strip()
        acc = None
        if acc_id_str.startswith("#"):
            num_str = acc_id_str.lstrip("#")
            if num_str.isdigit():
                acc = self.q("SELECT * FROM accounts WHERE player_no=?", (int(num_str),)).fetchone()
        elif acc_id_str.isdigit():
            acc = self.q("SELECT * FROM accounts WHERE id=?", (acc_id_str,)).fetchone()
            if acc is None:
                acc = self.q("SELECT * FROM accounts WHERE player_no=?", (int(acc_id_str),)).fetchone()
        else:
            acc = self.q("SELECT * FROM accounts WHERE id=?", (acc_id_str,)).fetchone()

        if acc is None:
            p = self.q("SELECT * FROM players WHERE id=?", (acc_id_str,)).fetchone()
            if p is not None:
                acc = self.q("SELECT * FROM accounts WHERE id=?", (p["id"],)).fetchone()

        if acc is None:
            lg = self.q("SELECT account_id FROM logins WHERE name_key=?", (acc_id_str.lower(),)).fetchone()
            if lg is not None:
                acc = self.q("SELECT * FROM accounts WHERE id=?", (lg["account_id"],)).fetchone()

        if acc is None:
            raise ApiError(404, "account not found")

        aid = acc["id"]
        t = now()

        acc_dict = dict(acc)
        acc_dict.pop("recovery_hash", None)
        player_num_str = f"#{acc['player_no']:06d}"
        acc_dict["player_number"] = player_num_str

        # Earlier names
        name_rows = self.q(
            "SELECT name, at FROM name_history WHERE account_id=? ORDER BY at ASC, id ASC",
            (aid,),
        ).fetchall()
        earlier_names = [nr["name"] for nr in name_rows]
        name_history = [{"name": nr["name"], "at": nr["at"]} for nr in name_rows]

        # Rating 30-day chart from rating_events
        today_idx = int(t) // 86400
        days_30 = [time.strftime("%Y-%m-%d", time.gmtime((today_idx - i) * 86400)) for i in range(29, -1, -1)]
        rev_events = self.q(
            "SELECT after, created FROM rating_events WHERE player=? ORDER BY created ASC, id ASC",
            (aid,),
        ).fetchall()

        rating_points = []
        current_r = acc["rating"]
        ev_idx = 0
        num_ev = len(rev_events)
        last_r = START_RATING
        if num_ev > 0:
            last_r = rev_events[0]["after"]

        for i in range(29, -1, -1):
            day_end_ts = (today_idx - i + 1) * 86400
            while ev_idx < num_ev and rev_events[ev_idx]["created"] <= day_end_ts:
                last_r = rev_events[ev_idx]["after"]
                ev_idx += 1
            d_str = days_30[29 - i]
            if i == 0:
                last_r = current_r
            rating_points.append({"day": d_str, "value": round(float(last_r), 1)})

        rating_svg = generate_inline_svg(rating_points, color="#1e90ff", label="Rating", zero_baseline=False)

        # Attack and defence stats
        atk_wins = acc["atk_wins"]
        atk_fights = acc["atk_fights"]
        atk_damage = acc["atk_damage"]
        def_wins = acc["def_wins"]
        def_fights = acc["def_fights"]
        def_damage_taken = acc["def_damage_taken"]
        stats = {
            "attack": {"wins": atk_wins, "fights": atk_fights, "damage": atk_damage},
            "defence": {"wins": def_wins, "fights": def_fights, "damage_taken": def_damage_taken},
        }

        # Current Dojo team (fighters, levels, total HP)
        dojo_team = {"fighters": [], "total_hp": 0, "count": 0}
        if acc["dojo"]:
            try:
                dojo_obj = json.loads(acc["dojo"])
                tot_hp = team_total_hp(dojo_obj)
                f_list = []
                for f in (dojo_obj.get("fighters") or []):
                    if isinstance(f, dict):
                        ci = f.get("characterInfo") or {}
                        prog = ci.get("progression") or {}
                        cached = ci.get("cachedInfo") or {}
                        hp_val = cached.get("maxHp")
                        if hp_val is None:
                            hp_val = (ci.get("health") or {}).get("hp", 0)
                        try:
                            hp_int = int(hp_val)
                        except (ValueError, TypeError):
                            hp_int = 0
                        lvl_val = prog.get("level", 1)
                        try:
                            lvl_int = int(lvl_val)
                        except (ValueError, TypeError):
                            lvl_int = 1
                        f_list.append({
                            "id": str(f.get("productid", "")),
                            "name": str(f.get("productid", "")),
                            "level": lvl_int,
                            "hp": hp_int,
                        })
                dojo_team = {
                    "fighters": f_list,
                    "total_hp": tot_hp,
                    "count": len(f_list),
                }
            except Exception:
                pass

        # Devices (first 8 chars only, first and last seen, bound by recovery yes/no)
        dev_rows = self.q(
            "SELECT device_hash, first_seen, last_seen, bound_at FROM devices WHERE account_id=? ORDER BY last_seen DESC",
            (aid,),
        ).fetchall()
        devices = []
        for dr in dev_rows:
            raw_h = dr["device_hash"] or ""
            short_h = raw_h[:8]
            bound = bool(dr["bound_at"] and dr["bound_at"] > 0)
            devices.append({
                "device_hash": short_h,
                "short_hash": short_h,
                "first_seen": dr["first_seen"],
                "last_seen": dr["last_seen"],
                "bound_by_recovery": bound,
                "bound": bound,
            })

        # Active sessions (created, expires, never the hash)
        sess_rows = self.q(
            "SELECT created, expires FROM sessions WHERE account_id=? AND expires > ? ORDER BY created DESC",
            (aid, t),
        ).fetchall()
        sessions = []
        for sr in sess_rows:
            sessions.append({
                "created": sr["created"],
                "expires": sr["expires"],
            })

        # Last 50 fights with rating changes
        fight_rows = self.q(
            """
            SELECT f.id, f.mode, f.attacker, f.defender, f.attacker_name, f.defender_name,
                   f.started, f.ended, f.winner, f.rounds_a, f.rounds_d, f.rated, f.status,
                   f.damage, f.duration_s
            FROM fights f
            WHERE (f.attacker=? OR f.defender=?)
              AND EXISTS (SELECT 1 FROM rating_events WHERE fight_id=f.id)
            ORDER BY f.id DESC
            LIMIT 50
            """,
            (aid, aid),
        ).fetchall()
        fights = []
        for fr in fight_rows:
            fd = dict(fr)
            revs = self.q(
                "SELECT before, after, reason_codes FROM rating_events WHERE fight_id=? AND player=? ORDER BY id ASC",
                (fr["id"], aid),
            ).fetchall()
            if revs:
                fd["rating_before"] = revs[0]["before"]
                fd["rating_after"] = revs[0]["after"]
                fd["rating_delta"] = revs[0]["after"] - revs[0]["before"]
            else:
                fd["rating_before"] = None
                fd["rating_after"] = None
                fd["rating_delta"] = None
            fights.append(fd)

        # Flags
        flag_rows = self.q(
            "SELECT id, account_id, kind, detail, at, reviewed FROM flags WHERE account_id=? ORDER BY at DESC, id DESC",
            (aid,),
        ).fetchall()
        flags = []
        for fl in flag_rows:
            flags.append({
                "id": fl["id"],
                "account_id": fl["account_id"],
                "kind": fl["kind"],
                "detail": fl["detail"] or "",
                "at": fl["at"],
                "reviewed": int(fl["reviewed"] or 0),
            })

        # Admin notes
        note_rows = self.q(
            "SELECT id, account_id, at, text FROM admin_notes WHERE account_id=? ORDER BY at DESC, id DESC",
            (aid,),
        ).fetchall()
        admin_notes = [
            {"id": nr["id"], "account_id": nr["account_id"], "at": nr["at"], "text": nr["text"]}
            for nr in note_rows
        ]

        # Bans
        ban_rows = self.q(
            "SELECT id, reason_code, reason_text, starts, ends, created_by, lifted_at, lifted_reason "
            "FROM bans WHERE account_id=? ORDER BY id DESC",
            (aid,),
        ).fetchall()
        bans = [dict(b) for b in ban_rows]
        active_ban = None
        for b in bans:
            if b["lifted_at"] is None and (b["ends"] is None or b["ends"] > t):
                active_ban = b
                break

        out = dict(acc_dict)
        out["account"] = acc_dict
        out["player_number"] = player_num_str
        out["earlier_names"] = earlier_names
        out["name_history"] = name_history
        out["rating_chart_svg"] = rating_svg
        out["rating_chart"] = rating_svg
        out["rating_history_30d"] = rating_points
        out["stats"] = stats
        out["dojo_team"] = dojo_team
        out["devices"] = devices
        out["sessions"] = sessions
        out["active_sessions"] = sessions
        out["flags"] = flags
        out["fights"] = fights
        out["admin_notes"] = admin_notes
        out["notes"] = admin_notes
        out["bans"] = bans
        out["active_ban"] = active_ban
        return out

    def admin_get_notes(self, account_id):
        if not account_id:
            raise ApiError(400, "missing account id")
        acc_id_str = str(account_id).strip()
        acc = None
        if acc_id_str.startswith("#") and acc_id_str[1:].isdigit():
            acc = self.q("SELECT id FROM accounts WHERE player_no=?", (int(acc_id_str[1:]),)).fetchone()
        elif acc_id_str.isdigit():
            acc = self.q("SELECT id FROM accounts WHERE id=?", (acc_id_str,)).fetchone()
            if acc is None:
                acc = self.q("SELECT id FROM accounts WHERE player_no=?", (int(acc_id_str),)).fetchone()
        else:
            acc = self.q("SELECT id FROM accounts WHERE id=?", (acc_id_str,)).fetchone()
        if acc is None:
            raise ApiError(404, "account not found")
        aid = acc["id"]
        rows = self.q(
            "SELECT id, account_id, at, text FROM admin_notes WHERE account_id=? ORDER BY at DESC, id DESC",
            (aid,),
        ).fetchall()
        notes = [{"id": r["id"], "account_id": r["account_id"], "at": r["at"], "text": r["text"]} for r in rows]
        return {"ok": True, "account_id": aid, "notes": notes}

    def admin_add_note(self, body, admin="local"):
        acc_id_str = str(body.get("account_id", "") if isinstance(body, dict) else "").strip()
        text = str(body.get("text", "") if isinstance(body, dict) else "").strip()
        if not acc_id_str:
            raise ApiError(400, "missing account_id")
        if not text:
            raise ApiError(400, "missing note text")
        acc = None
        if acc_id_str.startswith("#") and acc_id_str[1:].isdigit():
            acc = self.q("SELECT id FROM accounts WHERE player_no=?", (int(acc_id_str[1:]),)).fetchone()
        elif acc_id_str.isdigit():
            acc = self.q("SELECT id FROM accounts WHERE id=?", (acc_id_str,)).fetchone()
            if acc is None:
                acc = self.q("SELECT id FROM accounts WHERE player_no=?", (int(acc_id_str),)).fetchone()
        else:
            acc = self.q("SELECT id FROM accounts WHERE id=?", (acc_id_str,)).fetchone()
        if acc is None:
            raise ApiError(404, "account not found")
        aid = acc["id"]
        t = now()
        cur = self.q("INSERT INTO admin_notes (account_id, at, text) VALUES (?, ?, ?)", (aid, t, text))
        note_id = cur.lastrowid
        self.admin_log("add_note", aid, {"account_id": aid, "note_id": note_id, "text": text}, admin=admin)
        return {"ok": True, "id": note_id, "account_id": aid, "at": t, "text": text}

    def admin_revoke_sessions(self, body, admin="local"):
        acc_id_str = str(body.get("account_id", "") if isinstance(body, dict) else "").strip()
        if not acc_id_str:
            raise ApiError(400, "missing account_id")
        acc = None
        if acc_id_str.startswith("#") and acc_id_str[1:].isdigit():
            acc = self.q("SELECT id FROM accounts WHERE player_no=?", (int(acc_id_str[1:]),)).fetchone()
        elif acc_id_str.isdigit():
            acc = self.q("SELECT id FROM accounts WHERE id=?", (acc_id_str,)).fetchone()
            if acc is None:
                acc = self.q("SELECT id FROM accounts WHERE player_no=?", (int(acc_id_str),)).fetchone()
        else:
            acc = self.q("SELECT id FROM accounts WHERE id=?", (acc_id_str,)).fetchone()
        if acc is None:
            raise ApiError(404, "account not found")
        aid = acc["id"]
        count = self.q("SELECT COUNT(*) FROM sessions WHERE account_id=?", (aid,)).fetchone()[0]
        self.q("DELETE FROM sessions WHERE account_id=?", (aid,))
        self.admin_log("revoke_sessions", aid, {"account_id": aid, "revoked_count": count}, admin=admin)
        return {"ok": True, "account_id": aid, "revoked_count": count}

    def admin_log(self, action, target, detail=None, admin="local"):
        if detail is not None and not isinstance(detail, str):
            detail = json.dumps(detail)
        self.q(
            "INSERT INTO admin_log (at, admin, action, target, detail) VALUES (?, ?, ?, ?, ?)",
            (now(), str(admin or "local"), str(action), str(target), detail),
        )

    def admin_review_flag(self, arg, admin="local"):
        raw_id = arg.get("flag_id") if isinstance(arg, dict) else arg
        if raw_id is None:
            raise ApiError(400, "missing flag_id")
        try:
            flag_id = int(raw_id)
        except (ValueError, TypeError):
            raise ApiError(400, "invalid flag_id")
        row = self.q("SELECT * FROM flags WHERE id=?", (flag_id,)).fetchone()
        if row is None:
            raise ApiError(404, "flag not found")
        self.q("UPDATE flags SET reviewed=1 WHERE id=?", (flag_id,))
        self.admin_log(
            "review_flag",
            str(flag_id),
            {"flag_id": flag_id, "account_id": row["account_id"], "kind": row["kind"]},
            admin=admin,
        )
        return {"ok": True, "flag_id": flag_id, "reviewed": 1}

    def admin_ban(self, arg, admin="local"):
        if isinstance(arg, str):
            acc_id_raw = arg
            reason_code = "other"
            reason_text = "cli"
            length = "permanent"
        elif isinstance(arg, dict):
            acc_id_raw = arg.get("account_id") or arg.get("id") or arg.get("playerId") or ""
            reason_code = str(arg.get("reason_code", "")).strip().lower()
            reason_text = str(arg.get("reason_text", "") or arg.get("reason", "")).strip()
            raw_len = arg.get("length")
        else:
            raise ApiError(400, "bad request")

        if not acc_id_raw:
            raise ApiError(400, "missing account_id")

        aid = self._resolve_account_id(acc_id_raw)
        if not aid:
            raise ApiError(404, "account not found")

        if isinstance(arg, dict):
            # Handle CLI compatibility if called via dict with reason='cli'
            if reason_text == "cli" and not reason_code:
                reason_code = "other"
            if reason_text == "cli" and raw_len is None:
                length = "permanent"
            else:
                if not reason_code or reason_code not in VALID_BAN_REASONS:
                    raise ApiError(400, "invalid reason_code")
                if raw_len is None:
                    raise ApiError(400, "invalid length")
                raw_len_str = str(raw_len).strip().lower()
                if raw_len_str in BAN_LENGTHS:
                    length = raw_len_str
                elif isinstance(raw_len, (int, float)) and raw_len > 0:
                    length = raw_len
                else:
                    raise ApiError(400, "invalid length")

        t = now()
        starts = t
        if length == "permanent":
            ends = None
        elif isinstance(length, (int, float)):
            ends = starts + float(length)
        else:
            dur = BAN_LENGTHS.get(length)
            ends = starts + dur if dur is not None else None

        # Lift any currently active bans on this account
        self.q(
            "UPDATE bans SET lifted_at=?, lifted_reason='superseded' WHERE account_id=? AND lifted_at IS NULL",
            (t, aid),
        )

        cur = self.q(
            """
            INSERT INTO bans (account_id, reason_code, reason_text, starts, ends, created_by, lifted_at, lifted_reason)
            VALUES (?, ?, ?, ?, ?, ?, NULL, NULL)
            """,
            (aid, reason_code, reason_text, starts, ends, str(admin or "local")),
        )
        ban_id = cur.lastrowid

        self.q("UPDATE accounts SET status='banned' WHERE id=?", (aid,))
        self.q("UPDATE players SET banned=1 WHERE id=?", (aid,))

        # Ban every device hash of the account
        self.q(
            """
            INSERT OR REPLACE INTO banned_devices (device_hash, account_id, created)
            SELECT device_hash, account_id, ? FROM devices WHERE account_id=?
            """,
            (t, aid),
        )

        detail = {
            "account_id": aid,
            "status": "banned",
            "ban_id": ban_id,
            "reason_code": reason_code,
            "reason_text": reason_text,
            "length": str(length),
            "ends": ends,
        }
        self.admin_log("ban", aid, detail, admin=admin)
        return {"ok": True, "account_id": aid, "status": "banned", "ban_id": ban_id, "ends": ends}

    def admin_unban(self, arg, admin="local"):
        if isinstance(arg, str):
            acc_id_raw = arg
            reason = "cli"
        elif isinstance(arg, dict):
            acc_id_raw = arg.get("account_id") or arg.get("id") or arg.get("playerId") or ""
            reason = str(arg.get("reason", "") or arg.get("reason_text", "")).strip()
        else:
            raise ApiError(400, "bad request")

        if not acc_id_raw:
            raise ApiError(400, "missing account_id")

        aid = self._resolve_account_id(acc_id_raw)
        if not aid:
            raise ApiError(404, "account not found")

        if isinstance(arg, dict) and not reason:
            raise ApiError(400, "missing reason")

        t = now()
        self.q(
            "UPDATE bans SET lifted_at=?, lifted_reason=? WHERE account_id=? AND lifted_at IS NULL",
            (t, reason, aid),
        )
        self.q("UPDATE accounts SET status='ok' WHERE id=?", (aid,))
        self.q("UPDATE players SET banned=0 WHERE id=?", (aid,))
        self.q("DELETE FROM banned_devices WHERE account_id=?", (aid,))

        detail = {"account_id": aid, "status": "ok", "reason": reason}
        self.admin_log("unban", aid, detail, admin=admin)
        return {"ok": True, "account_id": aid, "status": "ok"}

    def admin_shadow_ban(self, arg, admin="local"):
        if isinstance(arg, str):
            acc_id_raw = arg
            reason = ""
        elif isinstance(arg, dict):
            acc_id_raw = arg.get("account_id") or arg.get("id") or arg.get("playerId") or ""
            reason = str(arg.get("reason", "") or arg.get("reason_text", "")).strip()
        else:
            raise ApiError(400, "bad request")

        aid = self._resolve_account_id(acc_id_raw)
        if not aid:
            raise ApiError(404, "account not found")

        self.q("UPDATE accounts SET status='flagged' WHERE id=?", (aid,))
        detail = {"account_id": aid, "status": "flagged"}
        if reason:
            detail["reason"] = reason
        self.admin_log("shadow_ban", aid, detail, admin=admin)
        return {"ok": True, "account_id": aid, "status": "flagged"}

    def admin_rename(self, arg, admin="local"):
        if isinstance(arg, str):
            acc_id_raw = arg
            reason = ""
        elif isinstance(arg, dict):
            acc_id_raw = arg.get("account_id") or arg.get("id") or arg.get("playerId") or ""
            reason = str(arg.get("reason", "") or arg.get("reason_text", "")).strip()
        else:
            raise ApiError(400, "bad request")

        aid = self._resolve_account_id(acc_id_raw)
        if not aid:
            raise ApiError(404, "account not found")

        acc = self.q("SELECT id, player_no, name FROM accounts WHERE id=?", (aid,)).fetchone()
        new_name = f"Fighter #{acc['player_no']}"
        old_name = acc["name"]
        t = now()

        if old_name != new_name:
            self.q("INSERT INTO name_history (account_id, name, at) VALUES (?, ?, ?)", (aid, old_name, t))

        self.q("UPDATE accounts SET name=? WHERE id=?", (new_name, aid))
        self.q("UPDATE players SET name=? WHERE id=?", (new_name, aid))

        detail = {"account_id": aid, "old_name": old_name, "new_name": new_name}
        if reason:
            detail["reason"] = reason
        self.admin_log("rename", aid, detail, admin=admin)
        return {"ok": True, "account_id": aid, "name": new_name, "old_name": old_name}

    def admin_reset_rating(self, arg, admin="local"):
        if not isinstance(arg, dict):
            raise ApiError(400, "bad request")

        acc_id_raw = arg.get("account_id") or arg.get("id") or arg.get("playerId") or ""
        reason = str(arg.get("reason", "") or arg.get("reason_text", "")).strip()
        if not reason:
            raise ApiError(400, "missing reason")

        aid = self._resolve_account_id(acc_id_raw)
        if not aid:
            raise ApiError(404, "account not found")

        raw_r = arg.get("rating")
        if raw_r is None or raw_r == "":
            target_rating = float(START_RATING)
        else:
            try:
                target_rating = float(raw_r)
            except (ValueError, TypeError):
                raise ApiError(400, "invalid rating")
            if target_rating < 0:
                raise ApiError(400, "rating must be non-negative")

        acc = self.q("SELECT rating FROM accounts WHERE id=?", (aid,)).fetchone()
        curr_rating = acc["rating"]
        t = now()

        self.q(
            """
            INSERT INTO rating_events (
                player, fight_id, before, after, expected, k, reason_codes, rule_version, created
            ) VALUES (?, NULL, ?, ?, NULL, NULL, ?, ?, ?)
            """,
            (aid, curr_rating, target_rating, json.dumps(["admin"]), RULE_VERSION, t),
        )
        self.q("UPDATE accounts SET rating=? WHERE id=?", (target_rating, aid))
        self.q("UPDATE players SET rating=? WHERE id=?", (target_rating, aid))

        detail = {
            "account_id": aid,
            "before": curr_rating,
            "after": target_rating,
            "delta": target_rating - curr_rating,
            "reason": reason,
        }
        self.admin_log("reset_rating", aid, detail, admin=admin)
        return {
            "ok": True,
            "account_id": aid,
            "rating": target_rating,
            "before": curr_rating,
            "delta": target_rating - curr_rating,
        }

    def admin_void_fight(self, arg, admin="local"):
        raw_id = arg.get("fight_id") if isinstance(arg, dict) else arg
        if raw_id is None:
            raise ApiError(400, "missing fight_id")
        try:
            fight_id = int(raw_id)
        except (ValueError, TypeError):
            raise ApiError(400, "invalid fight_id")
        fight = self.q("SELECT * FROM fights WHERE id=?", (fight_id,)).fetchone()
        if fight is None:
            raise ApiError(404, "fight not found")
        if fight["status"] == "voided":
            raise ApiError(409, "fight already voided")

        orig_events = self.q(
            "SELECT * FROM rating_events WHERE fight_id=? AND reason_codes NOT LIKE '%voided%'",
            (fight_id,),
        ).fetchall()

        t = now()
        self.q("UPDATE fights SET status='voided' WHERE id=?", (fight_id,))

        for ev in orig_events:
            pid = ev["player"]
            orig_delta = ev["after"] - ev["before"]
            rev_delta = -orig_delta

            acc = self.q("SELECT rating FROM accounts WHERE id=?", (pid,)).fetchone()
            if acc is not None:
                curr_rating = acc["rating"]
            else:
                p = self.q("SELECT rating FROM players WHERE id=?", (pid,)).fetchone()
                curr_rating = p["rating"] if p is not None else START_RATING

            new_rating = curr_rating + rev_delta

            self.q(
                """
                INSERT INTO rating_events (
                    player, fight_id, before, after, expected, k, reason_codes, rule_version, created
                ) VALUES (?, ?, ?, ?, NULL, NULL, ?, ?, ?)
                """,
                (pid, fight_id, curr_rating, new_rating, json.dumps(["voided"]), RULE_VERSION, t),
            )

            self.q("UPDATE accounts SET rating=? WHERE id=?", (new_rating, pid))
            self.q("UPDATE players SET rating=? WHERE id=?", (new_rating, pid))

        self.admin_log(
            "void_fight",
            str(fight_id),
            {"fight_id": fight_id, "attacker": fight["attacker"], "defender": fight["defender"]},
            admin=admin,
        )
        return {"ok": True, "fight_id": fight_id, "status": "voided"}

    def admin_bulk_void(self, arg, admin="local"):
        if isinstance(arg, dict):
            acc_id_raw = arg.get("account_id") or arg.get("id") or arg.get("playerId") or ""
            days_raw = arg.get("days") if "days" in arg else (arg.get("n_days") if "n_days" in arg else 7)
        elif isinstance(arg, (str, int)):
            acc_id_raw = str(arg)
            days_raw = 7
        else:
            raise ApiError(400, "bad request")

        if not acc_id_raw:
            raise ApiError(400, "missing account_id")

        aid = self._resolve_account_id(acc_id_raw)
        if not aid:
            raise ApiError(404, "account not found")

        try:
            n_days = int(days_raw)
            if n_days <= 0:
                raise ValueError
        except (ValueError, TypeError):
            raise ApiError(400, "invalid days")

        t = now()
        cutoff = t - n_days * 86400.0

        # Wins of account X against others in the last N days
        candidate_fights = self.q(
            """
            SELECT * FROM fights
            WHERE winner = ?
              AND ((attacker = ? AND defender != ?) OR (defender = ? AND attacker != ?))
              AND COALESCE(started, ended, 0) >= ?
              AND status != 'voided'
            ORDER BY id ASC
            """,
            (aid, aid, aid, aid, aid, cutoff),
        ).fetchall()

        voided_ids = []
        for fight in candidate_fights:
            fight_id = fight["id"]
            orig_events = self.q(
                "SELECT * FROM rating_events WHERE fight_id=? AND reason_codes NOT LIKE '%voided%'",
                (fight_id,),
            ).fetchall()

            self.q("UPDATE fights SET status='voided' WHERE id=?", (fight_id,))

            for ev in orig_events:
                pid = ev["player"]
                orig_delta = ev["after"] - ev["before"]
                rev_delta = -orig_delta

                acc = self.q("SELECT rating FROM accounts WHERE id=?", (pid,)).fetchone()
                if acc is not None:
                    curr_rating = acc["rating"]
                else:
                    p = self.q("SELECT rating FROM players WHERE id=?", (pid,)).fetchone()
                    curr_rating = p["rating"] if p is not None else START_RATING

                new_rating = curr_rating + rev_delta

                self.q(
                    """
                    INSERT INTO rating_events (
                        player, fight_id, before, after, expected, k, reason_codes, rule_version, created
                    ) VALUES (?, ?, ?, ?, NULL, NULL, ?, ?, ?)
                    """,
                    (pid, fight_id, curr_rating, new_rating, json.dumps(["voided"]), RULE_VERSION, t),
                )

                self.q("UPDATE accounts SET rating=? WHERE id=?", (new_rating, pid))
                self.q("UPDATE players SET rating=? WHERE id=?", (new_rating, pid))

            voided_ids.append(fight_id)

        # One admin_log row with the list of fight ids
        self.admin_log(
            "bulk_void",
            aid,
            {
                "account_id": aid,
                "days": n_days,
                "fight_ids": voided_ids,
                "count": len(voided_ids),
            },
            admin=admin,
        )
        return {
            "ok": True,
            "account_id": aid,
            "days": n_days,
            "voided_fights": voided_ids,
            "fight_ids": voided_ids,
            "count": len(voided_ids),
        }

    def admin_delete_account(self, arg, confirm_player_no=None, admin="local"):
        if isinstance(arg, dict):
            acc_id_raw = arg.get("account_id") or arg.get("id") or arg.get("playerId") or ""
            confirm = arg.get("confirm_player_no")
            if confirm is None:
                confirm = arg.get("confirmation")
            if confirm is None:
                confirm = arg.get("confirm")
            if confirm is None:
                confirm = arg.get("player_no")
        elif isinstance(arg, (str, int)):
            acc_id_raw = str(arg)
            confirm = confirm_player_no
        else:
            raise ApiError(400, "bad request")

        if not acc_id_raw:
            raise ApiError(400, "missing account_id")

        aid = self._resolve_account_id(acc_id_raw)
        if not aid:
            raise ApiError(404, "account not found")

        acc = self.q("SELECT id, player_no, name FROM accounts WHERE id=?", (aid,)).fetchone()
        if not acc:
            p = self.q("SELECT id, name FROM players WHERE id=?", (aid,)).fetchone()
            if not p:
                raise ApiError(404, "account not found")
            expected_player_no = None
        else:
            expected_player_no = acc["player_no"]

        if confirm is None or str(confirm).strip() == "":
            raise ApiError(400, "player number confirmation required")

        clean_confirm = str(confirm).strip().lstrip("#")
        if expected_player_no is not None:
            if not clean_confirm.isdigit() or int(clean_confirm) != expected_player_no:
                raise ApiError(400, "player number confirmation does not match")

        t = now()

        # Update fights to show 'Deleted player' for attacker/defender name
        self.q("UPDATE fights SET attacker_name='Deleted player', attacker_team=NULL WHERE attacker=?", (aid,))
        # The team snapshot holds the player's name too, so drop it.
        self.q("UPDATE fights SET defender_name='Deleted player', defender_team=NULL WHERE defender=?", (aid,))

        # Remove the deleted account's own rating_events (keeps OTHER players intact)
        self.q("DELETE FROM rating_events WHERE player=?", (aid,))

        # Remove accounts, players, devices, sessions, page_tokens, admin_notes, name_history, ai rows
        self.q("DELETE FROM accounts WHERE id=?", (aid,))
        self.q("DELETE FROM players WHERE id=?", (aid,))
        self.q("DELETE FROM devices WHERE account_id=?", (aid,))
        self.q("DELETE FROM sessions WHERE account_id=?", (aid,))
        self.q("DELETE FROM page_tokens WHERE account_id=?", (aid,))
        self.q("DELETE FROM admin_notes WHERE account_id=?", (aid,))
        self.q("DELETE FROM name_history WHERE account_id=?", (aid,))
        self.q("DELETE FROM ai WHERE owner=?", (aid,))

        # Clean up offers, flags, bans, banned_devices, idempotency
        self.q("DELETE FROM offers WHERE attacker=? OR defender=?", (aid, aid))
        self.q("DELETE FROM flags WHERE account_id=?", (aid,))
        self.q("DELETE FROM bans WHERE account_id=?", (aid,))
        self.q("DELETE FROM banned_devices WHERE account_id=?", (aid,))
        self.q("DELETE FROM idempotency WHERE account_id=?", (aid,))

        # Write admin_log (WITHOUT the deleted player's name)
        detail = {"player_no": expected_player_no} if expected_player_no is not None else {}
        self.admin_log("delete_account", aid, detail, admin=admin)

        return {"ok": True, "account_id": aid, "player_no": expected_player_no}

    def update_stats_daily(self, ts=None):
        t = now() if ts is None else float(ts)
        today_idx = int(t) // 86400
        # Only today: last_seen holds just the latest visit, so past days can't be recomputed.
        for d_idx in (today_idx,):
            d_start = d_idx * 86400
            d_end = d_start + 86400
            d_str = time.strftime("%Y-%m-%d", time.gmtime(d_start))

            fight_count = self.q(
                "SELECT COUNT(*) FROM fights WHERE COALESCE(started, ended) >= ? AND COALESCE(started, ended) < ?",
                (d_start, d_end),
            ).fetchone()[0]

            active_count = self.q(
                """
                SELECT COUNT(DISTINCT uid) FROM (
                    SELECT attacker AS uid FROM fights WHERE COALESCE(started, ended) >= ? AND COALESCE(started, ended) < ? AND attacker IS NOT NULL AND attacker != ''
                    UNION
                    SELECT id AS uid FROM accounts WHERE (last_seen >= ? AND last_seen < ?) OR (created >= ? AND created < ?)
                    UNION
                    SELECT id AS uid FROM players WHERE (last_seen >= ? AND last_seen < ?) OR (created >= ? AND created < ?)
                )
                """,
                (d_start, d_end, d_start, d_end, d_start, d_end, d_start, d_end, d_start, d_end),
            ).fetchone()[0]

            self.q(
                """
                INSERT INTO stats_daily (day, active_players, fights)
                VALUES (?, ?, ?)
                ON CONFLICT(day) DO UPDATE SET active_players=excluded.active_players, fights=excluded.fights
                """,
                (d_str, active_count, fight_count),
            )

    def admin_dashboard(self):
        t = now()
        day_start = (int(t) // 86400) * 86400
        week_start = t - 7 * 86400

        # Online now (5 min, 15 min, 24 h)
        online_5m = self.q(
            """
            SELECT COUNT(DISTINCT uid) FROM (
                SELECT id AS uid FROM accounts WHERE last_seen >= ?
                UNION
                SELECT id AS uid FROM players WHERE last_seen >= ?
            )
            """,
            (t - 300, t - 300),
        ).fetchone()[0]

        online_15m = self.q(
            """
            SELECT COUNT(DISTINCT uid) FROM (
                SELECT id AS uid FROM accounts WHERE last_seen >= ?
                UNION
                SELECT id AS uid FROM players WHERE last_seen >= ?
            )
            """,
            (t - 900, t - 900),
        ).fetchone()[0]

        online_24h = self.q(
            """
            SELECT COUNT(DISTINCT uid) FROM (
                SELECT id AS uid FROM accounts WHERE last_seen >= ?
                UNION
                SELECT id AS uid FROM players WHERE last_seen >= ?
            )
            """,
            (t - 86400, t - 86400),
        ).fetchone()[0]

        # Profiles
        v2_count = self.q("SELECT COUNT(DISTINCT account_id) FROM devices").fetchone()[0]
        v1_in_acc = self.q("SELECT COUNT(*) FROM accounts WHERE id NOT IN (SELECT account_id FROM devices)").fetchone()[0]
        v1_unmigrated = self.q("SELECT COUNT(*) FROM players WHERE id NOT IN (SELECT id FROM accounts)").fetchone()[0]
        v1_count = v1_in_acc + v1_unmigrated
        total_profiles = v1_count + v2_count

        new_today = self.q("SELECT COUNT(*) FROM accounts WHERE created >= ?", (day_start,)).fetchone()[0]
        new_this_week = self.q("SELECT COUNT(*) FROM accounts WHERE created >= ?", (week_start,)).fetchone()[0]

        # Fights
        fights_today = self.q("SELECT COUNT(*) FROM fights WHERE COALESCE(started, ended) >= ?", (day_start,)).fetchone()[0]
        fights_7d = self.q("SELECT COUNT(*) FROM fights WHERE COALESCE(started, ended) >= ?", (week_start,)).fetchone()[0]

        completed_today = self.q(
            "SELECT COUNT(*) FROM fights WHERE COALESCE(started, ended) >= ? AND winner IS NOT NULL AND status != 'voided'",
            (day_start,),
        ).fetchone()[0]
        atk_wins_today = self.q(
            "SELECT COUNT(*) FROM fights WHERE COALESCE(started, ended) >= ? AND winner IS NOT NULL AND winner = attacker AND status != 'voided'",
            (day_start,),
        ).fetchone()[0]

        if completed_today > 0:
            win_rate = round(atk_wins_today / completed_today, 4)
            win_rate_pct = round(atk_wins_today * 100.0 / completed_today, 1)
        else:
            win_rate = 0.0
            win_rate_pct = 0.0

        # Flags
        unreviewed_flags = self.q("SELECT COUNT(*) FROM flags WHERE reviewed = 0").fetchone()[0]
        total_flags = self.q("SELECT COUNT(*) FROM flags").fetchone()[0]

        # Bans
        has_bans_table = self.q("SELECT name FROM sqlite_master WHERE type='table' AND name='bans'").fetchone() is not None
        if has_bans_table:
            active_bans = self.q(
                """
                SELECT COUNT(DISTINCT aid) FROM (
                    SELECT account_id AS aid FROM bans WHERE lifted_at IS NULL AND (ends IS NULL OR ends > ?)
                    UNION
                    SELECT id AS aid FROM accounts WHERE status = 'banned' AND id NOT IN (
                        SELECT account_id FROM bans WHERE lifted_at IS NOT NULL OR (ends IS NOT NULL AND ends <= ?)
                    )
                )
                """,
                (t, t),
            ).fetchone()[0]
            temp_ending_24h = self.q(
                "SELECT COUNT(*) FROM bans WHERE lifted_at IS NULL AND ends IS NOT NULL AND ends > ? AND ends <= ?",
                (t, t + 86400),
            ).fetchone()[0]
        else:
            active_bans = self.q("SELECT COUNT(*) FROM accounts WHERE status = 'banned'").fetchone()[0]
            temp_ending_24h = 0

        # Health
        uptime_s = max(0.0, round(t - self.start_time, 2))
        uptime_str = format_uptime(uptime_s)

        db_size = 0
        wal_size = 0
        if hasattr(self, "db_path") and self.db_path != ":memory:":
            if os.path.exists(self.db_path):
                db_size = os.path.getsize(self.db_path)
            wal_file = self.db_path + "-wal"
            if os.path.exists(wal_file):
                wal_size = os.path.getsize(wal_file)

        last_backup = None
        last_backup_str = "none"
        b_list = self.list_backups()
        if b_list:
            last_backup = b_list[0]["mtime"]
            last_backup_str = b_list[0]["time"]
        else:
            backups_dirs = []
            if hasattr(self, "db_path") and self.db_path != ":memory:":
                backups_dirs.append(os.path.join(os.path.dirname(self.db_path), "backups"))
            backups_dirs.append(os.path.join(os.path.dirname(os.path.abspath(__file__)), "backups"))
            backups_dirs.append(os.path.join(os.getcwd(), "backups"))

            for b_dir in backups_dirs:
                if os.path.isdir(b_dir):
                    b_files = [os.path.join(b_dir, f) for f in os.listdir(b_dir) if os.path.isfile(os.path.join(b_dir, f))]
                    if b_files:
                        mtimes = [os.path.getmtime(f) for f in b_files]
                        if mtimes:
                            last_backup = max(mtimes)
                            last_backup_str = time.strftime("%Y-%m-%d %H:%M:%S", time.gmtime(last_backup))
                            break

        counters = self.get_request_counters(t)
        table_counts = self.get_table_counts()

        # 30-day stats
        today_idx = int(t) // 86400
        days_30 = [time.strftime("%Y-%m-%d", time.gmtime(max(0, (today_idx - i) * 86400))) for i in range(29, -1, -1)]
        daily_rows = self.q(
            "SELECT day, active_players, fights FROM stats_daily WHERE day >= ? ORDER BY day ASC",
            (days_30[0],),
        ).fetchall()
        stats_map = {r["day"]: r for r in daily_rows}

        active_players_30d = []
        fights_30d = []
        for d in days_30:
            row = stats_map.get(d)
            active_players_30d.append({"day": d, "value": row["active_players"] if row else 0})
            fights_30d.append({"day": d, "value": row["fights"] if row else 0})

        svg_active = generate_inline_svg(active_players_30d, color="#2ed573", label="Active Players")
        svg_fights = generate_inline_svg(fights_30d, color="#1e90ff", label="Fights per Day")

        return {
            "ok": True,
            "online": {
                "now": online_5m,
                "last_15m": online_15m,
                "last_24h": online_24h,
            },
            "profiles": {
                "total": total_profiles,
                "new_today": new_today,
                "new_this_week": new_this_week,
                "v1_only": v1_count,
                "v2": v2_count,
            },
            "fights": {
                "today": fights_today,
                "last_7d": fights_7d,
                "attacker_win_rate": win_rate_pct,
            },
            "flags": {
                "unreviewed": unreviewed_flags,
                "total": total_flags,
            },
            "bans": {
                "active": active_bans,
                "temp_ending_24h": temp_ending_24h,
            },
            "health": {
                "uptime": uptime_str,
                "uptime_s": uptime_s,
                "version": VERSION,
                "db_size": db_size,
                "wal_size": wal_size,
                "last_backup": last_backup,
                "last_backup_time": last_backup_str,
                "errors_last_hour": counters["total_4xx"] + counters["total_5xx"],
                "requests_60m": counters["total_requests"],
                "requests_per_min": counters["req_per_min"],
                "errors_4xx_60m": counters["total_4xx"],
                "errors_5xx_60m": counters["total_5xx"],
                "counters_minutes": counters["minutes"],
                "table_counts": table_counts,
            },
            "charts": {
                "active_players_30d": active_players_30d,
                "fights_30d": fights_30d,
            },
            "charts_svg": {
                "active_players": svg_active,
                "fights": svg_fights,
            },
        }

    def record_request(self, status, at=None):
        self.request_counters.record(status, at=at)

    def get_request_counters(self, at=None):
        return self.request_counters.get_last_60_minutes(at=at)

    def log(self, level, message):
        return log_server(level, message)

    def get_logs(self, level=None, newest_first=True):
        with LOG_LOCK:
            logs = list(LOG_RING_BUFFER)
        if level:
            lvl = str(level).strip().lower()
            if lvl in ("info", "warn", "error"):
                logs = [entry for entry in logs if entry.get("level") == lvl]
        if newest_first:
            return list(reversed(logs))
        return logs

    def get_setting(self, key, default=None):
        row = self.q("SELECT value FROM settings WHERE key=?", (key,)).fetchone()
        if row is None:
            return default
        return row["value"]

    def set_setting(self, key, value):
        val_str = "" if value is None else str(value)
        self.q(
            "INSERT INTO settings (key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value=excluded.value",
            (key, val_str),
        )

    def is_maintenance(self):
        val = self.get_setting("maintenance", "0")
        return str(val).lower() in ("1", "true", "yes", "on")

    def set_maintenance(self, enabled: bool, admin="local"):
        self.set_setting("maintenance", "1" if enabled else "0")
        self.admin_log("maintenance", "maintenance", {"enabled": bool(enabled)}, admin=admin)
        return {"ok": True, "maintenance": bool(enabled)}

    # Server-scheduled live events: shown in the game on top of the client's own weekly rotation
    # (TekkenOnline wraps getLiveEvents). Entry: {"metadataId": LiveEvents _id, "start": unix,
    # "end": unix, "location": "featured" | ""}. The client builds the event id "<metadataId>-<start>",
    # so start keys the players' progress: a new start = fresh progress.
    def _live_events_raw(self):
        try:
            data = json.loads(self.get_setting("live_events", "[]") or "[]")
        except ValueError:
            return []
        return data if isinstance(data, list) else []

    def get_live_events_v2(self):
        t = now()
        return {"events": [e for e in self._live_events_raw() if e.get("end", 0) > t]}

    def admin_set_live_events(self, body, admin="local"):
        events = body.get("events") if isinstance(body, dict) else None
        if not isinstance(events, list) or len(events) > 20:
            raise ApiError(400, "events must be a list (max 20)")
        clean = []
        for e in events:
            if not isinstance(e, dict):
                raise ApiError(400, "bad event")
            try:
                mid, start, end = int(e["metadataId"]), int(e["start"]), int(e["end"])
            except (KeyError, TypeError, ValueError):
                raise ApiError(400, "event needs metadataId, start, end (unix seconds)")
            loc = e.get("location", "featured")
            if mid <= 0 or end <= start or loc not in ("featured", ""):
                raise ApiError(400, "bad event values")
            clean.append({"metadataId": mid, "start": start, "end": end, "location": loc})
        self.set_setting("live_events", json.dumps(clean, separators=(",", ":")))
        self.admin_log("live_events", "live_events", {"events": clean}, admin=admin)
        return {"ok": True, "events": clean}

    def get_motd(self):
        return self.get_setting("motd", "")

    def set_motd(self, text, admin="local"):
        text_str = str(text or "").strip()
        self.set_setting("motd", text_str)
        self.admin_log("motd", "motd", {"motd": text_str}, admin=admin)
        return {"ok": True, "motd": text_str}

    def get_client_update_settings(self):
        try:
            latest = int(self.get_setting("client_latest_build", 0) or 0)
        except (ValueError, TypeError):
            latest = 0
        try:
            min_b = int(self.get_setting("client_min_build", 0) or 0)
        except (ValueError, TypeError):
            min_b = 0
        url = self.get_setting("client_update_url", "") or ""
        text = self.get_setting("client_update_text", "") or ""
        return {
            "client_latest_build": latest,
            "client_min_build": min_b,
            "client_update_url": url,
            "client_update_text": text,
        }

    def admin_client_update_get(self):
        return {"ok": True, **self.get_client_update_settings()}

    def set_client_update_settings(self, body, admin="local"):
        if not isinstance(body, dict):
            raise ApiError(400, "invalid body")

        raw_latest = body.get("client_latest_build")
        if raw_latest is None:
            raw_latest = self.get_setting("client_latest_build", 0)
        try:
            latest = int(raw_latest)
            if latest < 0:
                raise ValueError
        except (ValueError, TypeError):
            raise ApiError(400, "client_latest_build must be a non-negative integer")

        raw_min = body.get("client_min_build")
        if raw_min is None:
            raw_min = self.get_setting("client_min_build", 0)
        try:
            min_b = int(raw_min)
            if min_b < 0:
                raise ValueError
        except (ValueError, TypeError):
            raise ApiError(400, "client_min_build must be a non-negative integer")

        if min_b > latest:
            raise ApiError(400, "client_min_build must be <= client_latest_build")

        url = body.get("client_update_url")
        if url is None:
            url = self.get_setting("client_update_url", "") or ""
        url = str(url or "").strip()
        if url:
            if len(url) > 300:
                raise ApiError(400, "client_update_url must be at most 300 characters")
            if " " in url:
                raise ApiError(400, "client_update_url cannot contain spaces")
            if not (url.startswith("http://") or url.startswith("https://")):
                raise ApiError(400, "client_update_url must start with http:// or https://")

        text = body.get("client_update_text")
        if text is None:
            text = self.get_setting("client_update_text", "") or ""
        text = str(text or "").strip()
        if len(text) > 300:
            raise ApiError(400, "client_update_text must be at most 300 characters")

        self.set_setting("client_latest_build", latest)
        self.set_setting("client_min_build", min_b)
        self.set_setting("client_update_url", url)
        self.set_setting("client_update_text", text)

        out = {
            "ok": True,
            "client_latest_build": latest,
            "client_min_build": min_b,
            "client_update_url": url,
            "client_update_text": text,
        }
        self.admin_log("client_update", "settings", out, admin=admin)
        return out

    def _validate_message_data(self, data, existing=None):
        if not isinstance(data, dict):
            raise ApiError(400, "invalid body")

        # kind
        if "kind" in data or existing is None:
            kind = str(data.get("kind") or "").strip().lower()
            if kind not in ("news", "update"):
                raise ApiError(400, "kind must be 'news' or 'update'")
        else:
            kind = existing["kind"]

        # title
        if "title" in data or existing is None:
            title = str(data.get("title") or "").strip()
            if not (1 <= len(title) <= 60):
                raise ApiError(400, "title must be 1 to 60 characters")
        else:
            title = existing["title"]

        # body
        if "body" in data or existing is None:
            body = str(data.get("body") or "")
            if len(body) > 600:
                raise ApiError(400, "body must be at most 600 characters")
        else:
            body = existing["body"]

        # link_url
        if "link_url" in data or existing is None:
            raw_url = data.get("link_url")
            if raw_url is not None and str(raw_url).strip() != "":
                link_url = str(raw_url).strip()
                if len(link_url) > 300:
                    raise ApiError(400, "link_url must be at most 300 characters")
                if " " in link_url:
                    raise ApiError(400, "link_url cannot contain spaces")
                if not (link_url.startswith("http://") or link_url.startswith("https://")):
                    raise ApiError(400, "link_url must start with http:// or https://")
            else:
                link_url = None
        else:
            link_url = existing["link_url"]

        # link_label
        if "link_label" in data or existing is None:
            raw_label = data.get("link_label")
            if raw_label is not None and str(raw_label).strip() != "":
                link_label = str(raw_label).strip()
                if len(link_label) > 24:
                    raise ApiError(400, "link_label must be at most 24 characters")
            else:
                link_label = "Open link"
        else:
            link_label = existing["link_label"]

        # min_build
        if "min_build" in data or existing is None:
            raw_min = data.get("min_build")
            if raw_min is not None and str(raw_min).strip() != "":
                try:
                    min_build = int(raw_min)
                    if min_build < 0:
                        raise ValueError
                except (ValueError, TypeError):
                    raise ApiError(400, "min_build must be a non-negative integer")
            else:
                min_build = None
        else:
            min_build = existing["min_build"]

        # max_build
        if "max_build" in data or existing is None:
            raw_max = data.get("max_build")
            if raw_max is not None and str(raw_max).strip() != "":
                try:
                    max_build = int(raw_max)
                    if max_build < 0:
                        raise ValueError
                except (ValueError, TypeError):
                    raise ApiError(400, "max_build must be a non-negative integer")
            else:
                max_build = None
        else:
            max_build = existing["max_build"]

        if min_build is not None and max_build is not None and min_build > max_build:
            raise ApiError(400, "min_build must be <= max_build")

        # starts_at
        if "starts_at" in data or existing is None:
            raw_starts = data.get("starts_at")
            if raw_starts is not None and str(raw_starts).strip() != "":
                try:
                    starts_at = float(raw_starts)
                except (ValueError, TypeError):
                    raise ApiError(400, "starts_at must be a unix timestamp")
            else:
                starts_at = None
        else:
            starts_at = existing["starts_at"]

        # ends_at
        if "ends_at" in data or existing is None:
            raw_ends = data.get("ends_at")
            if raw_ends is not None and str(raw_ends).strip() != "":
                try:
                    ends_at = float(raw_ends)
                except (ValueError, TypeError):
                    raise ApiError(400, "ends_at must be a unix timestamp")
            else:
                ends_at = None
        else:
            ends_at = existing["ends_at"]

        if starts_at is not None and ends_at is not None and starts_at > ends_at:
            raise ApiError(400, "starts_at must be <= ends_at")

        # active
        if "active" in data or existing is None:
            val = data.get("active")
            if val is None:
                active = 1
            elif isinstance(val, bool):
                active = 1 if val else 0
            elif isinstance(val, (int, float)):
                active = 1 if int(val) != 0 else 0
            elif str(val).strip().lower() in ("1", "true", "yes", "on"):
                active = 1
            else:
                active = 0
        else:
            active = existing["active"]

        return {
            "kind": kind,
            "title": title,
            "body": body,
            "link_url": link_url,
            "link_label": link_label,
            "min_build": min_build,
            "max_build": max_build,
            "starts_at": starts_at,
            "ends_at": ends_at,
            "active": active,
        }

    def admin_message_create(self, body, admin="local"):
        fields = self._validate_message_data(body)
        t = now()
        cur = self.q(
            "INSERT INTO messages (kind, title, body, link_url, link_label, min_build, max_build, starts_at, ends_at, active, created_at, created_by) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
            (
                fields["kind"],
                fields["title"],
                fields["body"],
                fields["link_url"],
                fields["link_label"],
                fields["min_build"],
                fields["max_build"],
                fields["starts_at"],
                fields["ends_at"],
                fields["active"],
                t,
                str(admin or "local"),
            ),
        )
        msg_id = cur.lastrowid
        fields["id"] = msg_id
        fields["created_at"] = t
        fields["created_by"] = str(admin or "local")
        self.admin_log("message_create", str(msg_id), {"kind": fields["kind"], "title": fields["title"]}, admin=admin)
        return {"ok": True, "id": msg_id, "message": fields}

    def admin_message_update(self, body, admin="local"):
        if not isinstance(body, dict):
            raise ApiError(400, "invalid body")
        raw_id = body.get("id")
        if raw_id is None:
            raise ApiError(400, "missing id")
        try:
            msg_id = int(raw_id)
        except (ValueError, TypeError):
            raise ApiError(400, "invalid id")
        row = self.q("SELECT * FROM messages WHERE id=?", (msg_id,)).fetchone()
        if not row:
            raise ApiError(404, "message not found")
        fields = self._validate_message_data(body, existing=dict(row))
        self.q(
            "UPDATE messages SET kind=?, title=?, body=?, link_url=?, link_label=?, min_build=?, max_build=?, starts_at=?, ends_at=?, active=? WHERE id=?",
            (
                fields["kind"],
                fields["title"],
                fields["body"],
                fields["link_url"],
                fields["link_label"],
                fields["min_build"],
                fields["max_build"],
                fields["starts_at"],
                fields["ends_at"],
                fields["active"],
                msg_id,
            ),
        )
        fields["id"] = msg_id
        self.admin_log("message_update", str(msg_id), {"id": msg_id, "title": fields["title"]}, admin=admin)
        return {"ok": True, "id": msg_id, "message": fields}

    def admin_message_end(self, body, admin="local"):
        if not isinstance(body, dict):
            raise ApiError(400, "invalid body")
        raw_id = body.get("id")
        if raw_id is None:
            raise ApiError(400, "missing id")
        try:
            msg_id = int(raw_id)
        except (ValueError, TypeError):
            raise ApiError(400, "invalid id")
        row = self.q("SELECT * FROM messages WHERE id=?", (msg_id,)).fetchone()
        if not row:
            raise ApiError(404, "message not found")
        self.q("UPDATE messages SET active=0 WHERE id=?", (msg_id,))
        self.admin_log("message_end", str(msg_id), {"id": msg_id}, admin=admin)
        return {"ok": True, "id": msg_id, "active": 0}

    def admin_message_delete(self, body, admin="local"):
        if not isinstance(body, dict):
            raise ApiError(400, "invalid body")
        raw_id = body.get("id")
        if raw_id is None:
            raise ApiError(400, "missing id")
        try:
            msg_id = int(raw_id)
        except (ValueError, TypeError):
            raise ApiError(400, "invalid id")
        if "confirm" in body and body["confirm"] is not None:
            try:
                confirm_id = int(body["confirm"])
                if confirm_id != msg_id:
                    raise ApiError(400, "confirmation id does not match")
            except (ValueError, TypeError):
                raise ApiError(400, "confirmation id does not match")
        row = self.q("SELECT * FROM messages WHERE id=?", (msg_id,)).fetchone()
        if not row:
            raise ApiError(404, "message not found")
        self.q("DELETE FROM messages WHERE id=?", (msg_id,))
        self.admin_log("message_delete", str(msg_id), {"id": msg_id}, admin=admin)
        return {"ok": True, "id": msg_id}

    def admin_get_messages(self):
        t = now()
        rows = self.q("SELECT * FROM messages ORDER BY id DESC").fetchall()
        out = []
        for r in rows:
            if not r["active"]:
                status = "off"
            elif r["starts_at"] is not None and t < r["starts_at"]:
                status = "scheduled"
            elif r["ends_at"] is not None and t > r["ends_at"]:
                status = "ended"
            else:
                status = "live"
            out.append({
                "id": r["id"],
                "kind": r["kind"],
                "title": r["title"],
                "body": r["body"],
                "link_url": r["link_url"],
                "link_label": r["link_label"],
                "min_build": r["min_build"],
                "max_build": r["max_build"],
                "starts_at": r["starts_at"],
                "ends_at": r["ends_at"],
                "active": r["active"],
                "created_at": r["created_at"],
                "created_by": r["created_by"],
                "status": status,
            })
        return {"ok": True, "messages": out}

    def get_news_v2(self, raw_build=None):
        try:
            build = int(raw_build)
            if build < 0:
                build = 0
        except (ValueError, TypeError):
            build = 0

        t = now()
        rows = self.q(
            "SELECT id, kind, title, body, link_url, link_label FROM messages "
            "WHERE active=1 "
            "AND (starts_at IS NULL OR starts_at <= ?) "
            "AND (ends_at IS NULL OR ends_at >= ?) "
            "AND (min_build IS NULL OR min_build <= ?) "
            "AND (max_build IS NULL OR max_build >= ?) "
            "ORDER BY id DESC LIMIT 20",
            (t, t, build, build),
        ).fetchall()

        messages = [
            {
                "id": r["id"],
                "kind": r["kind"],
                "title": r["title"],
                "body": r["body"],
                "link_url": r["link_url"],
                "link_label": r["link_label"],
            }
            for r in rows
        ]

        up = self.get_client_update_settings()
        latest = up["client_latest_build"]
        min_b = up["client_min_build"]

        available = (build < latest) if latest > 0 else False
        required = (build < min_b) if min_b > 0 else False

        return {
            "messages": messages,
            "update": {
                "latest_build": latest,
                "min_build": min_b,
                "url": up["client_update_url"],
                "text": up["client_update_text"],
                "available": available,
                "required": required,
            },
        }

    def get_limits(self):
        return {
            "RATE_PER_MIN": RATE_PER_MIN,
            "REGISTER_PER_HOUR": REGISTER_PER_HOUR,
            "NEW_ACCOUNTS_PER_DAY": NEW_ACCOUNTS_PER_DAY,
            "MAX_DAILY_FIGHTS": MAX_DAILY_FIGHTS,
            "DEFENDER_DAILY_LOSS_CAP": DEFENDER_DAILY_LOSS_CAP,
            "MIN_ROUND_S": MIN_ROUND_S,
            "FIGHT_EXPIRY_S": FIGHT_EXPIRY_S,
            "SESSION_TTL_S": SESSION_TTL_S,
        }

    def admin_settings(self):
        return {
            "ok": True,
            "limits": self.get_limits(),
            "maintenance": self.is_maintenance(),
            "motd": self.get_setting("motd", ""),
        }

    def get_table_counts(self):
        tables = [
            "players", "accounts", "devices", "sessions",
            "fights", "fight_rounds", "rating_events", "offers",
            "flags", "bans", "banned_devices", "admin_log",
            "stats_daily", "admin_notes", "settings", "messages",
            "patch_versions", "patch_files",
        ]
        counts = {}
        for t in tables:
            try:
                row = self.q(f"SELECT COUNT(*) FROM {t}").fetchone()
                counts[t] = row[0] if row else 0
            except Exception:
                pass
        return counts

    def get_backups_dir(self):
        if hasattr(self, "backups_dir") and self.backups_dir:
            return os.path.abspath(self.backups_dir)
        if hasattr(self, "db_path") and self.db_path != ":memory:":
            return os.path.join(os.path.dirname(os.path.abspath(self.db_path)), "backups")
        return os.path.join(os.path.dirname(os.path.abspath(__file__)), "backups")

    def create_backup(self, dest_filename=None, backup_dir=None, admin="local"):
        b_dir = os.path.abspath(backup_dir) if backup_dir else self.get_backups_dir()
        os.makedirs(b_dir, exist_ok=True)
        # Outside request transaction: commit any pending changes first
        self.db.commit()

        if not dest_filename:
            time_str = time.strftime("%Y%m%d-%H%M", time.localtime(now()))
            dest_filename = f"tekken-{time_str}.db"
            if os.path.exists(os.path.join(b_dir, dest_filename)):
                dest_filename = f"tekken-{time_str}-{int(now()) % 60:02d}.db"
        dest_path = os.path.join(b_dir, dest_filename)

        # Online SQLite backup
        dest_conn = sqlite3.connect(dest_path)
        try:
            self.db.backup(dest_conn)
        finally:
            dest_conn.close()
        size = os.path.getsize(dest_path) if os.path.exists(dest_path) else 0

        # Keep newest 14 backups
        pruned = self.prune_backups(backup_dir=b_dir, keep=14)

        # Audit write
        self.admin_log("backup", dest_filename, {
            "filename": dest_filename,
            "path": dest_path,
            "size": size,
            "pruned": pruned,
        }, admin=admin)
        self.db.commit()

        return {
            "ok": True,
            "filename": dest_filename,
            "path": dest_path,
            "size": size,
            "pruned": pruned,
        }

    def prune_backups(self, backup_dir=None, keep=14):
        b_dir = os.path.abspath(backup_dir) if backup_dir else self.get_backups_dir()
        if not os.path.isdir(b_dir):
            return []
        files = []
        for f in os.listdir(b_dir):
            fp = os.path.join(b_dir, f)
            if os.path.isfile(fp) and f.startswith("tekken-") and f.endswith(".db"):
                files.append((os.path.getmtime(fp), f, fp))
        files.sort(key=lambda x: (x[0], x[1]), reverse=True)
        removed = []
        if len(files) > keep:
            to_delete = files[keep:]
            for mtime, name, path in to_delete:
                try:
                    os.remove(path)
                    removed.append(name)
                except OSError:
                    pass
        return removed

    def list_backups(self, backup_dir=None):
        b_dir = os.path.abspath(backup_dir) if backup_dir else self.get_backups_dir()
        if not os.path.isdir(b_dir):
            return []
        files = []
        for f in os.listdir(b_dir):
            fp = os.path.join(b_dir, f)
            if os.path.isfile(fp) and f.startswith("tekken-") and f.endswith(".db"):
                st = os.stat(fp)
                files.append({
                    "filename": f,
                    "size": st.st_size,
                    "mtime": st.st_mtime,
                    "time": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(st.st_mtime)),
                })
        files.sort(key=lambda x: (x["mtime"], x["filename"]), reverse=True)
        return files

    def nightly_backup(self, backup_dir=None):
        with self.lock:
            try:
                self.cleanup_retention(180)
                return self.create_backup(backup_dir=backup_dir, admin="nightly")
            except Exception:
                self.db.rollback()
                raise

    def admin_count(self):
        row = self.q("SELECT COUNT(*) FROM admins").fetchone()
        return row[0] if row else 0

    def add_admin(self, name, password):
        if not name or not isinstance(name, str):
            raise ValueError("admin name cannot be empty")
        name = name.strip()
        if not name:
            raise ValueError("admin name cannot be empty")
        if not password:
            raise ValueError("admin password cannot be empty")
        pw_hash, salt = hash_admin_password(password)
        t = now()
        existing = self.q("SELECT name FROM admins WHERE name=?", (name,)).fetchone()
        if existing:
            self.q(
                "UPDATE admins SET pw_hash=?, salt=?, failed_count=0, locked_until=NULL WHERE name=?",
                (pw_hash, salt, name),
            )
        else:
            self.q(
                "INSERT INTO admins (name, pw_hash, salt, created, last_login, failed_count, locked_until) VALUES (?, ?, ?, ?, NULL, 0, NULL)",
                (name, pw_hash, salt, t),
            )
        self.db.commit()
        return {"ok": True, "name": name}

    def remove_admin(self, name):
        name = str(name or "").strip()
        self.q("DELETE FROM admin_sessions WHERE admin=?", (name,))
        self.q("DELETE FROM admins WHERE name=?", (name,))
        self.db.commit()
        return {"ok": True, "name": name}

    def admin_login(self, name, password):
        t = now()
        if not name or not password or not isinstance(name, str) or not isinstance(password, str):
            hashlib.scrypt(b"dummy", salt=b"0" * 16, n=2**14, r=8, p=1)
            raise ApiError(401, "invalid login")

        name = name.strip()
        row = self.q("SELECT * FROM admins WHERE name=?", (name,)).fetchone()
        if row is None:
            hashlib.scrypt(b"dummy", salt=b"0" * 16, n=2**14, r=8, p=1)
            raise ApiError(401, "invalid login")

        locked_until = row["locked_until"]
        if locked_until is not None:
            if locked_until > t:
                raise ApiError(401, "invalid login", keep=True)
            self.q("UPDATE admins SET locked_until=NULL, failed_count=0 WHERE name=?", (name,))
            row = self.q("SELECT * FROM admins WHERE name=?", (name,)).fetchone()

        if not verify_admin_password(password, row["pw_hash"], row["salt"]):
            new_failed = (row["failed_count"] or 0) + 1
            if new_failed >= ADMIN_LOCKOUT_ATTEMPTS:
                lock_until = t + ADMIN_LOCKOUT_TTL_S
                self.q(
                    "UPDATE admins SET failed_count=?, locked_until=? WHERE name=?",
                    (new_failed, lock_until, name),
                )
            else:
                self.q("UPDATE admins SET failed_count=? WHERE name=?", (new_failed, name))
            raise ApiError(401, "invalid login", keep=True)

        self.q(
            "UPDATE admins SET last_login=?, failed_count=0, locked_until=NULL WHERE name=?",
            (t, name),
        )
        raw_token = secrets.token_hex(32)
        tok_hash = hashlib.sha256(raw_token.encode("utf-8")).hexdigest()
        expires = t + ADMIN_SESSION_TTL_S
        self.q(
            "INSERT INTO admin_sessions (token_hash, admin, created, expires) VALUES (?, ?, ?, ?)",
            (tok_hash, name, t, expires),
        )
        return {"ok": True, "token": raw_token, "admin": name, "expires": expires}

    def auth_admin_session(self, token):
        if not token or not isinstance(token, str):
            return None
        tok_hash = hashlib.sha256(token.encode("utf-8")).hexdigest()
        t = now()
        sess = self.q("SELECT * FROM admin_sessions WHERE token_hash=?", (tok_hash,)).fetchone()
        if sess is None:
            return None
        if sess["expires"] < t:
            self.q("DELETE FROM admin_sessions WHERE token_hash=?", (tok_hash,))
            return None
        admin_row = self.q("SELECT name FROM admins WHERE name=?", (sess["admin"],)).fetchone()
        if admin_row is None:
            self.q("DELETE FROM admin_sessions WHERE token_hash=?", (tok_hash,))
            return None
        return sess["admin"]

    def delete_admin_session(self, token):
        if not token or not isinstance(token, str):
            return
        tok_hash = hashlib.sha256(token.encode("utf-8")).hexdigest()
        self.q("DELETE FROM admin_sessions WHERE token_hash=?", (tok_hash,))



ROUTES = {
    "/v1/register": Store.register,
    "/v1/dojo": Store.put_dojo,
    "/v1/ai/put": Store.put_ai,
    "/v1/ai/get": Store.get_ai,
    "/v1/opponents": Store.opponents,
    "/v1/result": Store.result,
    "/v1/leaderboard": Store.leaderboard,
    "/v1/me": Store.me,
    "/v2/auth/device": Store.auth_device,
    "/v2/auth/recover": Store.auth_recover,
    "/v2/me": Store.me_v2,
    "/v2/fight/start": Store.fight_start_v2,
    "/v2/fight/end": Store.fight_end_v2,
    "/v2/leaderboard": Store.leaderboard_v2,
    "/v2/history": Store.history_v2,
    "/v2/history/fight": Store.history_fight_v2,
    "/v2/history/away": Store.history_away_v2,
    "/v2/history/report": Store.history_report_v2,
    "/v2/history/rating": Store.history_rating_v2,
    "/v2/history/token": Store.history_token_v2,
    "/v2/season/current": Store.season_current_v2,
    "/v2/season/board": Store.season_board_v2,
    "/v2/season/history": Store.season_history_v2,
    "/v2/badge/show": Store.badge_show_v2,
    "/v2/cup/current": Store.cup_current_v2,
    "/v2/cup/optout": Store.cup_optout_v2,
    "/v2/vs/result": Store.vs_result,
    "/v2/vs/leaderboard": Store.vs_leaderboard,
    "/v2/vs/history": Store.vs_history,
}


LOGIN_HTML = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Admin Login - Tekken Server</title>
<style>
  :root {
    --bg: #12141a;
    --card-bg: #1a1e27;
    --border: #2a3040;
    --text: #e0e6ed;
    --text-muted: #8c9ba5;
    --primary-btn: #1e90ff;
    --danger-btn: #e84118;
    --font: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Helvetica, Arial, sans-serif;
  }
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    background-color: var(--bg);
    color: var(--text);
    font-family: var(--font);
    display: flex;
    align-items: center;
    justify-content: center;
    min-height: 100vh;
    padding: 20px;
  }
  .login-card {
    background: var(--card-bg);
    border: 1px solid var(--border);
    border-radius: 8px;
    padding: 32px;
    width: 100%;
    max-width: 380px;
    box-shadow: 0 8px 24px rgba(0,0,0,0.5);
  }
  h1 {
    font-size: 1.4rem;
    font-weight: 700;
    margin-bottom: 6px;
    color: #fff;
    text-align: center;
  }
  .subtitle {
    color: var(--text-muted);
    font-size: 0.85rem;
    text-align: center;
    margin-bottom: 24px;
  }
  .form-group {
    margin-bottom: 16px;
  }
  label {
    display: block;
    font-size: 0.85rem;
    font-weight: 600;
    margin-bottom: 6px;
    color: var(--text-muted);
  }
  input[type="text"], input[type="password"] {
    width: 100%;
    background: #0f1117;
    border: 1px solid var(--border);
    color: var(--text);
    padding: 10px 12px;
    border-radius: 4px;
    font-size: 0.95rem;
    outline: none;
  }
  input[type="text"]:focus, input[type="password"]:focus {
    border-color: var(--primary-btn);
  }
  button {
    width: 100%;
    background: var(--primary-btn);
    color: #fff;
    border: none;
    border-radius: 4px;
    padding: 10px;
    font-size: 0.95rem;
    font-weight: 600;
    cursor: pointer;
    margin-top: 8px;
    transition: opacity 0.15s ease;
  }
  button:hover { opacity: 0.9; }
  button:disabled { opacity: 0.5; cursor: not-allowed; }
  .msg-error {
    background: #7f1d1d;
    color: #fca5a5;
    padding: 10px 12px;
    border-radius: 4px;
    font-size: 0.85rem;
    margin-bottom: 16px;
    display: none;
    text-align: center;
  }
</style>
</head>
<body>
  <div class="login-card">
    <h1>Tekken Server Admin</h1>
    <div class="subtitle">Please sign in to continue</div>
    <div id="errorMsg" class="msg-error"></div>
    <form id="loginForm" onsubmit="handleLogin(event)">
      <div class="form-group">
        <label for="name">Admin Username</label>
        <input type="text" id="name" required autocomplete="username" autofocus>
      </div>
      <div class="form-group">
        <label for="password">Password</label>
        <input type="password" id="password" required autocomplete="current-password">
      </div>
      <button type="submit" id="loginBtn">Log In</button>
    </form>
  </div>
  <script>
    async function handleLogin(e) {
      e.preventDefault();
      const errBox = document.getElementById('errorMsg');
      errBox.style.display = 'none';
      const name = document.getElementById('name').value.trim();
      const password = document.getElementById('password').value;
      const btn = document.getElementById('loginBtn');
      btn.disabled = true;
      try {
        const res = await fetch('/admin/api/login', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ name: name, password: password })
        });
        const data = await res.json().catch(() => ({}));
        if (!res.ok) {
          errBox.textContent = data.error || 'Invalid login';
          errBox.style.display = 'block';
          btn.disabled = false;
          return;
        }
        window.location.href = '/admin';
      } catch (err) {
        errBox.textContent = 'Connection error';
        errBox.style.display = 'block';
        btn.disabled = false;
      }
    }
  </script>
</body>
</html>
"""


ADMIN_HTML = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Tekken Dojo Admin</title>
<style>
  :root {
    --bg: #12141a;
    --card-bg: #1a1e27;
    --border: #2a3040;
    --text: #e0e6ed;
    --text-muted: #8c9ba5;
    --accent: #ff4757;
    --primary: #2ed573;
    --primary-btn: #1e90ff;
    --danger-btn: #e84118;
    --warning: #ffa502;
    --font: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Helvetica, Arial, sans-serif;
  }
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    background-color: var(--bg);
    color: var(--text);
    font-family: var(--font);
    line-height: 1.5;
    padding: 20px;
  }
  header {
    display: flex;
    justify-content: space-between;
    align-items: center;
    border-bottom: 1px solid var(--border);
    padding-bottom: 16px;
    margin-bottom: 24px;
    flex-wrap: wrap;
    gap: 12px;
  }
  h1 { font-size: 1.6rem; font-weight: 700; color: #fff; }
  h2 { font-size: 1.2rem; font-weight: 600; margin-bottom: 12px; color: #fff; }
  .search-box {
    display: flex;
    gap: 8px;
  }
  input[type="text"], input[type="number"], select {
    background: #0f1117;
    border: 1px solid var(--border);
    color: var(--text);
    padding: 8px 12px;
    border-radius: 4px;
    font-size: 0.9rem;
    outline: none;
  }
  input[type="text"] {
    min-width: 250px;
  }
  input[type="text"]:focus, input[type="number"]:focus, select:focus {
    border-color: var(--primary-btn);
  }
  button {
    cursor: pointer;
    border: none;
    border-radius: 4px;
    padding: 6px 12px;
    font-size: 0.85rem;
    font-weight: 600;
    transition: opacity 0.15s ease;
  }
  button:hover { opacity: 0.85; }
  button:disabled { opacity: 0.4; cursor: not-allowed; }
  .btn-primary { background: var(--primary-btn); color: #fff; }
  .btn-success { background: var(--primary); color: #000; }
  .btn-danger { background: var(--danger-btn); color: #fff; }
  .btn-warning { background: var(--warning); color: #000; }
  .btn-sm { padding: 4px 8px; font-size: 0.8rem; }
  .badge {
    display: inline-block;
    padding: 2px 6px;
    border-radius: 4px;
    font-size: 0.75rem;
    font-weight: 600;
  }
  .badge-ok { background: #134e48; color: #5eead4; }
  .badge-banned { background: #7f1d1d; color: #fca5a5; }
  .badge-flagged { background: #78350f; color: #fde68a; }
  .badge-unreviewed { background: #78350f; color: #fde68a; }
  .badge-reviewed { background: #1f2937; color: #9ca3af; }
  .badge-voided { background: #4c1d95; color: #ddd6fe; }
  .badge-info { background: #0e7490; color: #cffafe; }
  .badge-warn { background: #78350f; color: #fde68a; }
  .badge-error { background: #7f1d1d; color: #fca5a5; }
  .nav-tabs {
    display: flex;
    gap: 8px;
    border-bottom: 1px solid var(--border);
    padding-bottom: 12px;
    margin-bottom: 24px;
    flex-wrap: wrap;
  }
  .tab-btn {
    background: #181b24;
    color: var(--text-muted);
    border: 1px solid var(--border);
    padding: 8px 16px;
    border-radius: 4px;
    font-size: 0.9rem;
    font-weight: 600;
  }
  .tab-btn:hover { background: #222734; color: #fff; }
  .tab-btn.active {
    background: var(--primary-btn);
    color: #fff;
    border-color: var(--primary-btn);
  }
  .log-line {
    font-family: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, monospace;
    font-size: 0.8rem;
    white-space: pre-wrap;
    word-break: break-all;
  }
  .layout {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 24px;
  }
  @media (max-width: 1024px) {
    .layout { grid-template-columns: 1fr; }
  }
  .card {
    background: var(--card-bg);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 16px;
    overflow: hidden;
  }
  .table-wrap {
    overflow-x: auto;
    max-height: 480px;
    overflow-y: auto;
  }
  table {
    width: 100%;
    border-collapse: collapse;
    font-size: 0.85rem;
    text-align: left;
  }
  th, td {
    padding: 8px 10px;
    border-bottom: 1px solid var(--border);
  }
  th {
    background: #151821;
    color: var(--text-muted);
    font-weight: 600;
    position: sticky;
    top: 0;
    z-index: 1;
  }
  tr:hover td { background: rgba(255,255,255,0.02); }
  .acc-grid {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(180px, 1fr));
    gap: 12px;
    margin-bottom: 16px;
  }
  .stat-box {
    background: #13161e;
    border: 1px solid var(--border);
    border-radius: 4px;
    padding: 10px;
  }
  .stat-label { font-size: 0.75rem; color: var(--text-muted); }
  .stat-val { font-size: 1.1rem; font-weight: 700; color: #fff; margin-top: 4px; word-break: break-all; }
  .actions-bar {
    display: flex;
    gap: 8px;
    margin-bottom: 16px;
  }
  .msg-banner {
    padding: 10px 14px;
    border-radius: 4px;
    margin-bottom: 16px;
    display: none;
    font-size: 0.9rem;
  }
  .msg-error { background: #450a0a; color: #fecaca; border: 1px solid #7f1d1d; }
  .msg-success { background: #064e3b; color: #a7f3d0; border: 1px solid #047857; }
  .link-btn {
    background: none;
    border: none;
    color: var(--primary-btn);
    text-decoration: underline;
    cursor: pointer;
    padding: 0;
    font: inherit;
  }
  .dash-grid {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(200px, 1fr));
    gap: 16px;
  }
  .tile-card {
    display: flex;
    flex-direction: column;
    justify-content: space-between;
    padding: 14px;
    background: var(--card-bg);
    border: 1px solid var(--border);
    border-radius: 6px;
  }
  .tile-title {
    font-size: 0.8rem;
    font-weight: 600;
    color: var(--text-muted);
    text-transform: uppercase;
    letter-spacing: 0.5px;
  }
  .tile-val {
    font-size: 1.8rem;
    font-weight: 700;
    color: #fff;
    margin: 4px 0 8px 0;
  }
  .tile-sub {
    font-size: 0.8rem;
    color: var(--text-muted);
    display: flex;
    justify-content: space-between;
    gap: 8px;
    flex-wrap: wrap;
  }
  .tile-sub strong {
    color: var(--text);
  }
  .charts-grid {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 16px;
  }
  @media (max-width: 900px) {
    .charts-grid { grid-template-columns: 1fr; }
  }
</style>
</head>
<body>
  <header>
    <div style="display: flex; align-items: center; gap: 12px;">
      <h1>Tekken Dojo Admin</h1>
      <span class="badge badge-reviewed" id="autoRefreshBadge">Auto-refresh: 30s</span>
    </div>
    <div class="search-box">
      <input type="text" id="searchInput" placeholder="Player # (#123), login name, or ID">
      <button class="btn-primary" onclick="searchFromHeader()">Search / Open</button>
      <button class="btn-sm" style="background: #2a3040; color: #fff;" onclick="logoutAdmin()">Log Out</button>
    </div>
  </header>

  <div id="banner" class="msg-banner"></div>

  <!-- Navigation Tabs -->
  <nav class="nav-tabs">
    <button class="tab-btn active" id="tabBtnDashboard" onclick="switchTab('dashboard')">Dashboard &amp; Moderation</button>
    <button class="tab-btn" id="tabBtnOps" onclick="switchTab('ops')">Server Operations &amp; Settings</button>
    <button class="tab-btn" id="tabBtnLogs" onclick="switchTab('logs')">Server Logs</button>
    <button class="tab-btn" id="tabBtnSeasons" onclick="switchTab('seasons')">Seasons</button>
    <button class="tab-btn" id="tabBtnCups" onclick="switchTab('cups')">Cups</button>
    <button class="tab-btn" id="tabBtnVs" onclick="switchTab('vs')">VS Matches</button>
    <button class="tab-btn" id="tabBtnSaves" onclick="switchTab('saves')">Cloud Saves</button>
  </nav>

  <!-- Tab 1: Dashboard & Moderation -->
  <div id="viewDashboard">
    <!-- Dashboard Overview (Home Screen) -->
    <section id="dashboardSection" style="margin-bottom: 24px;">
      <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px;">
        <h2>Dashboard Overview</h2>
        <button class="btn-primary btn-sm" onclick="loadDashboard()">Refresh Dashboard</button>
      </div>

      <div class="dash-grid">
        <!-- 1. Online Now -->
        <div class="card tile-card">
          <div class="tile-title">Online Now</div>
          <div class="tile-val" id="tileOnlineNow">-</div>
          <div class="tile-sub">
            <span>15 min: <strong id="tileOnline15m">-</strong></span>
            <span>24 h: <strong id="tileOnline24h">-</strong></span>
          </div>
        </div>

        <!-- 2. Profiles -->
        <div class="card tile-card">
          <div class="tile-title">Profiles</div>
          <div class="tile-val" id="tileProfilesTotal">-</div>
          <div class="tile-sub">
            <span>Today: <strong id="tileProfilesToday">-</strong></span>
            <span>7d: <strong id="tileProfilesWeek">-</strong></span>
          </div>
          <div class="tile-sub" style="margin-top: 4px; border-top: 1px solid var(--border); padding-top: 4px;">
            <span>v1-only: <strong id="tileProfilesV1">-</strong></span>
            <span>v2: <strong id="tileProfilesV2">-</strong></span>
          </div>
        </div>

        <!-- 3. Fights -->
        <div class="card tile-card">
          <div class="tile-title">Fights</div>
          <div class="tile-val" id="tileFightsToday">-</div>
          <div class="tile-sub">
            <span>7 days: <strong id="tileFights7d">-</strong></span>
            <span>Atk Win: <strong id="tileFightsWinRate">-</strong></span>
          </div>
        </div>

        <!-- 4. Flags -->
        <div class="card tile-card">
          <div class="tile-title">Moderation Flags</div>
          <div class="tile-val" id="tileFlagsUnreviewed" style="color: var(--warning);">-</div>
          <div class="tile-sub">
            <span>Total: <strong id="tileFlagsTotal">-</strong></span>
            <a href="#flagsQueue" class="link-btn">Go to Queue &darr;</a>
          </div>
        </div>

        <!-- 5. Bans -->
        <div class="card tile-card">
          <div class="tile-title">Active Bans</div>
          <div class="tile-val" id="tileBansActive" style="color: var(--accent);">-</div>
          <div class="tile-sub">
            <span>Ending &le;24h: <strong id="tileBansEnding24h">-</strong></span>
          </div>
        </div>

        <!-- 6. Health -->
        <div class="card tile-card">
          <div class="tile-title">Server Health</div>
          <div style="font-size: 0.8rem; margin-top: 6px; line-height: 1.5;">
            <div>Uptime: <strong id="tileHealthUptime">-</strong></div>
            <div>Version: <strong id="tileHealthVersion">-</strong></div>
            <div>DB: <strong id="tileHealthDb">-</strong> | WAL: <strong id="tileHealthWal">-</strong></div>
            <div>Backup: <strong id="tileHealthBackup">-</strong></div>
            <div>Requests (60m): <strong id="tileHealthReqs">-</strong> (<span id="tileHealthRpm">-</span>/min)</div>
            <div>Errors (60m): 4xx: <strong id="tileHealth4xx">-</strong> | 5xx: <strong id="tileHealth5xx">-</strong></div>
          </div>
        </div>
      </div>

    <div class="charts-grid" style="margin-top: 16px;">
      <div class="card">
        <h3 style="font-size: 0.95rem; margin-bottom: 8px; color: var(--text-muted);">Daily Active Players (30 Days)</h3>
        <div id="chartActiveSvg" style="min-height: 120px;"></div>
      </div>
      <div class="card">
        <h3 style="font-size: 0.95rem; margin-bottom: 8px; color: var(--text-muted);">Fights per Day (30 Days)</h3>
        <div id="chartFightsSvg" style="min-height: 120px;"></div>
      </div>
    </div>
  </section>

  <div id="flagsQueue" style="margin-bottom: 12px;"></div>

  <div class="layout">
    <!-- Left Column: Player Search & Directory + Flags Queue -->
    <div style="display: flex; flex-direction: column; gap: 24px;">
      <!-- Player Search & Directory -->
      <div class="card">
        <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px;">
          <h2>Player Search &amp; Directory</h2>
          <button class="btn-primary btn-sm" onclick="triggerPlayerSearch()">Refresh</button>
        </div>
        <div style="display: flex; gap: 8px; margin-bottom: 12px; flex-wrap: wrap;">
          <input type="text" id="playerSearchInput" placeholder="Search by #123, name, login name, or ID" style="flex: 1; min-width: 160px;" onkeydown="if(event.key==='Enter')triggerPlayerSearch()">
          <select id="playerSortSelect" onchange="triggerPlayerSearch()">
            <option value="rating">Sort by Rating</option>
            <option value="last_seen">Sort by Last Seen</option>
            <option value="created">Sort by Created</option>
          </select>
          <button class="btn-primary" onclick="triggerPlayerSearch()">Search</button>
        </div>
        <div class="table-wrap" style="max-height: 380px;">
          <table>
            <thead>
              <tr>
                <th>Player #</th>
                <th>Name</th>
                <th>Rating</th>
                <th>Status</th>
                <th>Last Seen</th>
                <th>Action</th>
              </tr>
            </thead>
            <tbody id="playersTableBody">
              <tr><td colspan="6" style="text-align: center; color: var(--text-muted);">Loading players...</td></tr>
            </tbody>
          </table>
        </div>
        <div style="display: flex; justify-content: space-between; align-items: center; margin-top: 12px;">
          <button class="btn-primary btn-sm" id="prevPageBtn" onclick="changePage(-1)" disabled>&larr; Prev</button>
          <span id="pageInfo" style="font-size: 0.85rem; color: var(--text-muted);">-</span>
          <button class="btn-primary btn-sm" id="nextPageBtn" onclick="changePage(1)" disabled>Next &rarr;</button>
        </div>
      </div>

      <!-- Moderation: Flags Queue -->
      <div class="card">
        <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px; flex-wrap: wrap; gap: 8px;">
          <h2>Moderation: Flags Queue</h2>
          <div style="display: flex; gap: 8px; align-items: center;">
            <select id="flagKindSelect" onchange="loadFlags()">
              <option value="">All Kinds</option>
            </select>
            <button class="btn-primary btn-sm" onclick="loadFlags()">Refresh</button>
          </div>
        </div>
        <div class="table-wrap" style="max-height: 420px;">
          <table>
            <thead>
              <tr>
                <th>ID</th>
                <th>Kind</th>
                <th>Detail</th>
                <th>Date</th>
                <th>Status</th>
                <th>Actions</th>
              </tr>
            </thead>
            <tbody id="flagsTableBody">
              <tr><td colspan="6" style="text-align: center; color: var(--text-muted);">Loading flags...</td></tr>
            </tbody>
          </table>
        </div>
      </div>

      <!-- Suspicious Pairs -->
      <div class="card">
        <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px;">
          <div>
            <h2>Suspicious Pairs (Win Trading)</h2>
            <small style="color: var(--text-muted); font-size: 0.8rem;">Pairs fighting &gt;10 times in the last 7 days</small>
          </div>
          <button class="btn-primary btn-sm" onclick="loadSuspiciousPairs()">Refresh</button>
        </div>
        <div class="table-wrap" style="max-height: 240px;">
          <table>
            <thead>
              <tr>
                <th>Account 1</th>
                <th>Account 2</th>
                <th>Fights</th>
                <th>Win Split</th>
                <th>Actions</th>
              </tr>
            </thead>
            <tbody id="pairsTableBody">
              <tr><td colspan="5" style="text-align: center; color: var(--text-muted);">Loading suspicious pairs...</td></tr>
            </tbody>
          </table>
        </div>
      </div>

      <!-- New Account Bursts -->
      <div class="card">
        <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 8px;">
          <h2>New-Account Bursts (Last 24h)</h2>
          <button class="btn-primary btn-sm" onclick="loadBursts()">Refresh</button>
        </div>
        <div id="burstsSummaryInfo" style="font-size: 0.8rem; color: var(--text-muted); margin-bottom: 10px;"></div>
        <div class="table-wrap" style="max-height: 220px;">
          <table>
            <thead>
              <tr>
                <th>Hour</th>
                <th>Accounts Created</th>
                <th>3x Threshold</th>
                <th>Status</th>
              </tr>
            </thead>
            <tbody id="burstsTableBody">
              <tr><td colspan="4" style="text-align: center; color: var(--text-muted);">Loading bursts...</td></tr>
            </tbody>
          </table>
        </div>
      </div>
    </div>

    <!-- Right Column: Player Profile & Inspector -->
    <div class="card">
      <h2>Player Profile &amp; Inspector</h2>
      <div id="accountPlaceholder" style="color: var(--text-muted); padding: 20px 0;">
        Search for an account or click "Inspect" in the player directory to inspect profile.
      </div>
      <div id="accountContent" style="display: none;">
        <div class="actions-bar" id="accountActions"></div>
        <div id="accountEarlierNames" style="font-size: 0.85rem; color: var(--text-muted); margin-bottom: 12px;"></div>
        <div class="acc-grid" id="accountStats"></div>

        <!-- 30-Day Rating Chart -->
        <h3 style="font-size: 1rem; margin: 16px 0 8px 0; color: #fff;">Rating History (30 Days)</h3>
        <div id="accountRatingChart" style="min-height: 120px; margin-bottom: 16px; background: #13161e; border: 1px solid var(--border); border-radius: 4px; padding: 10px;"></div>

        <!-- Dojo Team -->
        <div style="display: flex; justify-content: space-between; align-items: center; margin: 16px 0 8px 0;">
          <h3 style="font-size: 1rem; color: #fff;">Current Dojo Team</h3>
          <span id="accountDojoHp" style="font-size: 0.85rem; color: var(--primary); font-weight: 600;"></span>
        </div>
        <div class="table-wrap" style="max-height: 160px; margin-bottom: 16px;">
          <table>
            <thead>
              <tr>
                <th>Fighter / Product ID</th>
                <th>Level</th>
                <th>Max HP</th>
              </tr>
            </thead>
            <tbody id="accountDojoBody"></tbody>
          </table>
        </div>

        <!-- Linked Devices -->
        <h3 style="font-size: 1rem; margin: 16px 0 8px 0; color: #fff;">Linked Devices <small style="font-size: 0.75rem; color: var(--text-muted);">(first 8 chars of hash only)</small></h3>
        <div class="table-wrap" style="max-height: 160px; margin-bottom: 16px;">
          <table>
            <thead>
              <tr>
                <th>Device Hash</th>
                <th>First Seen</th>
                <th>Last Seen</th>
                <th>Bound by Recovery</th>
              </tr>
            </thead>
            <tbody id="accountDevicesBody"></tbody>
          </table>
        </div>

        <!-- Login & cloud saves -->
        <div style="display: flex; justify-content: space-between; align-items: center; margin: 16px 0 8px 0;">
          <h3 style="font-size: 1rem; color: #fff;">Login &amp; Cloud Saves</h3>
          <button class="btn-warning btn-sm" onclick="issueResetCode()">Password Reset Code</button>
        </div>
        <div id="accountLoginInfo" style="font-size: 0.85rem; color: var(--text-muted); margin-bottom: 8px;"></div>
        <div id="accountSaveSummary" style="font-size: 0.85rem; margin-bottom: 8px;"></div>
        <div id="accountSaveActions" style="display: flex; gap: 8px; flex-wrap: wrap; margin-bottom: 8px;">
          <button class="btn-sm" onclick="openSaveEditor(null)">View / edit JSON</button>
          <button class="btn-sm" onclick="downloadSave(null)">Download</button>
          <button class="btn-sm" onclick="document.getElementById('saveUploadFile').click()">Upload player.json</button>
          <input type="file" id="saveUploadFile" accept=".json,application/json" style="display: none;" onchange="uploadSaveFile(this)">
          <button class="btn-sm" onclick="copySaveTo()">Copy to account...</button>
          <button class="btn-danger btn-sm" onclick="deleteCloudSave()">Delete cloud save</button>
        </div>
        <div id="accountWalletEdit" style="display: flex; gap: 8px; flex-wrap: wrap; align-items: flex-end; margin-bottom: 8px;"></div>
        <div class="table-wrap" style="max-height: 200px; margin-bottom: 16px;">
          <table>
            <thead>
              <tr><th>Rev</th><th>Kind</th><th>Size</th><th>Saved</th><th></th></tr>
            </thead>
            <tbody id="accountSavesBody"></tbody>
          </table>
        </div>

        <!-- Active Sessions -->
        <div style="display: flex; justify-content: space-between; align-items: center; margin: 16px 0 8px 0;">
          <h3 style="font-size: 1rem; color: #fff;">Active Sessions</h3>
          <button class="btn-danger btn-sm" onclick="revokeSessions()">Revoke All Sessions</button>
        </div>
        <div class="table-wrap" style="max-height: 160px; margin-bottom: 16px;">
          <table>
            <thead>
              <tr>
                <th>Created</th>
                <th>Expires</th>
              </tr>
            </thead>
            <tbody id="accountSessionsBody"></tbody>
          </table>
        </div>

        <!-- Admin Notes -->
        <h3 style="font-size: 1rem; margin: 16px 0 8px 0; color: #fff;">Admin Notes <small style="font-size: 0.75rem; color: var(--text-muted);">(internal - never shown to players)</small></h3>
        <div class="table-wrap" style="max-height: 160px; margin-bottom: 8px;">
          <table>
            <thead>
              <tr>
                <th>Date</th>
                <th>Note Text</th>
              </tr>
            </thead>
            <tbody id="accountNotesBody"></tbody>
          </table>
        </div>
        <div style="display: flex; gap: 8px; margin-bottom: 16px;">
          <input type="text" id="newNoteInput" placeholder="Add an admin note..." style="flex: 1;" onkeydown="if(event.key==='Enter')addAdminNote()">
          <button class="btn-primary btn-sm" onclick="addAdminNote()">Add Note</button>
        </div>

        <!-- Account Flags -->
        <h3 style="font-size: 1rem; margin: 16px 0 8px 0; color: #fff;">Account Flags</h3>
        <div class="table-wrap" style="max-height: 160px; margin-bottom: 16px;">
          <table>
            <thead>
              <tr>
                <th>ID</th>
                <th>Kind</th>
                <th>Detail</th>
                <th>Date</th>
                <th>Status</th>
                <th>Action</th>
              </tr>
            </thead>
            <tbody id="accountFlagsBody"></tbody>
          </table>
        </div>

        <!-- Recent Fights -->
        <h3 style="font-size: 1rem; margin: 16px 0 8px 0; color: #fff;">Recent Fights (Last 50 Rated)</h3>
        <div class="table-wrap" style="max-height: 260px;">
          <table>
            <thead>
              <tr>
                <th>Fight ID</th>
                <th>Opponent</th>
                <th>Role</th>
                <th>Result</th>
                <th>Rating Change</th>
                <th>Status</th>
                <th>Action</th>
              </tr>
            </thead>
            <tbody id="fightsTableBody"></tbody>
          </table>
        </div>
      </div>
    </div>
  </div>
  </div> <!-- /viewDashboard -->

  <!-- Tab 2: Server Operations & Settings -->
  <div id="viewOps" style="display: none;">
    <div style="display: grid; grid-template-columns: 1fr 1fr; gap: 24px; margin-bottom: 24px;">
      <!-- Maintenance Mode Card -->
      <div class="card">
        <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px;">
          <h2>Maintenance Mode</h2>
          <span id="maintStatusBadge" class="badge badge-ok">OFF</span>
        </div>
        <p style="font-size: 0.85rem; color: var(--text-muted); margin-bottom: 16px;">
          When active, fight creation (<code>/v2/fight/start</code> and <code>/v1/opponents</code>) returns <strong>503 {"error":"maintenance"}</strong> so no new matches start during updates. Reads (profiles, leaderboards, health) keep working.
        </p>
        <button id="maintToggleBtn" class="btn-warning" onclick="toggleMaintenance()">Toggle Maintenance Mode</button>
      </div>

      <!-- Client Update Card -->
      <div class="card">
        <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px;">
          <h2>Client Update</h2>
          <button class="btn-primary btn-sm" onclick="loadClientUpdate()">Refresh</button>
        </div>
        <p style="font-size: 0.85rem; color: var(--text-muted); margin-bottom: 12px;">
          Configure client build requirements. Requests without any build value are not blocked (for backwards compatibility with old clients). The update gate takes effect once client build U2 ships.
        </p>
        <div style="display: flex; flex-direction: column; gap: 10px;">
          <div style="display: grid; grid-template-columns: 1fr 1fr; gap: 10px;">
            <div>
              <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Latest Build</label>
              <input type="number" id="clientLatestBuild" min="0" placeholder="0" style="width: 100%;">
            </div>
            <div>
              <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Minimum Build</label>
              <input type="number" id="clientMinBuild" min="0" placeholder="0" style="width: 100%;">
            </div>
          </div>
          <div>
            <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Download URL</label>
            <input type="text" id="clientUpdateUrl" maxlength="300" placeholder="Download URL (http or https)..." style="width: 100%;">
          </div>
          <div>
            <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Update Notice Text</label>
            <textarea id="clientUpdateText" rows="2" maxlength="300" placeholder="A new update is available..." style="width: 100%; resize: vertical;"></textarea>
          </div>
          <div>
            <button class="btn-primary btn-sm" onclick="saveClientUpdate()">Save</button>
          </div>
        </div>
      </div>
    </div>

    <!-- Messages Card -->
    <div class="card" style="margin-bottom: 24px;">
      <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px; flex-wrap: wrap; gap: 8px;">
        <div>
          <h2>Messages &amp; Announcements</h2>
          <small style="color: var(--text-muted); font-size: 0.8rem;">Manage news announcements, update notices, and the MOTD banner.</small>
        </div>
        <div style="display: flex; gap: 8px;">
          <button class="btn-primary btn-sm" onclick="loadMessages()">Refresh Messages</button>
          <button class="btn-primary btn-sm" style="background: #374151;" onclick="resetMessageForm()">+ New Message</button>
        </div>
      </div>

      <div class="table-wrap" style="max-height: 280px; margin-bottom: 20px;">
        <table>
          <thead>
            <tr>
              <th style="width: 50px;">ID</th>
              <th style="width: 80px;">Kind</th>
              <th>Title</th>
              <th style="width: 100px;">Status</th>
              <th style="width: 90px;">Builds</th>
              <th style="width: 180px;">Schedule</th>
              <th style="width: 180px;">Actions</th>
            </tr>
          </thead>
          <tbody id="messagesTableBody">
            <tr><td colspan="7" style="text-align: center; color: var(--text-muted); padding: 16px;">Loading messages...</td></tr>
          </tbody>
        </table>
      </div>

      <!-- New/Edit Form & Live Phone Preview -->
      <div style="display: grid; grid-template-columns: 1fr 280px; gap: 24px; background: rgba(0,0,0,0.2); padding: 16px; border-radius: 6px; border: 1px solid var(--border); margin-bottom: 20px;">
        <div>
          <h3 id="msgFormHeading" style="font-size: 0.95rem; margin-bottom: 12px; color: #fff;">New Message</h3>
          <input type="hidden" id="msgId" value="">
          <div style="display: grid; grid-template-columns: 140px 1fr; gap: 12px; margin-bottom: 10px;">
            <div>
              <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Kind</label>
              <select id="msgKind" style="width: 100%;" onchange="updateMessagePreview()">
                <option value="news">News</option>
                <option value="update">Update</option>
              </select>
            </div>
            <div>
              <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Title (1-60 chars)</label>
              <input type="text" id="msgTitle" maxlength="60" placeholder="Announcement headline" style="width: 100%;" oninput="updateMessagePreview()">
            </div>
          </div>
          <div style="margin-bottom: 10px;">
            <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Body (0-600 chars, plain text)</label>
            <textarea id="msgBody" rows="3" maxlength="600" placeholder="Detailed announcement text..." style="width: 100%; resize: vertical;" oninput="updateMessagePreview()"></textarea>
          </div>
          <div style="display: grid; grid-template-columns: 2fr 1fr; gap: 12px; margin-bottom: 10px;">
            <div>
              <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Link URL (optional, http or https)</label>
              <input type="text" id="msgLinkUrl" maxlength="300" placeholder="Link URL (http or https)..." style="width: 100%;" oninput="updateMessagePreview()">
            </div>
            <div>
              <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Link Button Label</label>
              <input type="text" id="msgLinkLabel" maxlength="24" placeholder="Open link" style="width: 100%;" oninput="updateMessagePreview()">
            </div>
          </div>
          <div style="display: grid; grid-template-columns: 1fr 1fr 1fr 1fr; gap: 10px; margin-bottom: 12px;">
            <div>
              <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Min Build</label>
              <input type="number" id="msgMinBuild" min="0" placeholder="Any" style="width: 100%;">
            </div>
            <div>
              <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Max Build</label>
              <input type="number" id="msgMaxBuild" min="0" placeholder="Any" style="width: 100%;">
            </div>
            <div>
              <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Starts (empty = now)</label>
              <input type="datetime-local" id="msgStartsAt" style="width: 100%;">
            </div>
            <div>
              <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Ends (empty = never)</label>
              <input type="datetime-local" id="msgEndsAt" style="width: 100%;">
            </div>
          </div>
          <div style="display: flex; align-items: center; justify-content: space-between;">
            <label style="display: flex; align-items: center; gap: 6px; font-size: 0.85rem; cursor: pointer; color: var(--text);">
              <input type="checkbox" id="msgActive" checked> Active
            </label>
            <div style="display: flex; gap: 8px;">
              <button class="btn-primary btn-sm" id="msgSaveBtn" onclick="saveMessage()">Create Message</button>
              <button class="btn-primary btn-sm" style="background: #374151;" onclick="resetMessageForm()">Cancel</button>
            </div>
          </div>
        </div>

        <!-- Phone Preview Box -->
        <div>
          <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 8px;">In-Game Preview</label>
          <div style="border: 2px solid #374151; border-radius: 14px; background: #0f172a; padding: 14px; min-height: 200px; display: flex; flex-direction: column; justify-content: space-between; box-shadow: 0 4px 12px rgba(0,0,0,0.5);">
            <div>
              <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 8px;">
                <span id="previewKind" class="badge badge-ok" style="font-size: 0.65rem;">NEWS</span>
                <span style="font-size: 0.65rem; color: #64748b;">Tekken Mobile</span>
              </div>
              <div id="previewTitle" style="font-weight: 700; font-size: 0.9rem; color: #f8fafc; margin-bottom: 6px; word-break: break-word;">Announcement Title</div>
              <div id="previewBody" style="font-size: 0.78rem; color: #94a3b8; line-height: 1.35; word-break: break-word; white-space: pre-wrap;">Message preview body will appear here...</div>
            </div>
            <div id="previewLinkContainer" style="margin-top: 12px; display: none;">
              <div id="previewLinkLabel" style="background: #2563eb; color: #fff; text-align: center; padding: 5px 10px; border-radius: 6px; font-size: 0.75rem; font-weight: 600;">Open link</div>
            </div>
          </div>
        </div>
      </div>

      <!-- Keep MOTD Text Box inside Messages Card -->
      <hr style="border: 0; border-top: 1px solid var(--border); margin: 20px 0 16px 0;">
      <div>
        <div style="margin-bottom: 8px;">
          <h3 style="font-size: 0.9rem; color: var(--text);">Server MOTD (Message of the Day)</h3>
          <p style="font-size: 0.8rem; color: var(--text-muted);">
            Returned directly as <code>"motd"</code> by <code>/v2/me</code>. When empty, the title of the newest active news message is returned instead.
          </p>
        </div>
        <div style="display: flex; gap: 8px;">
          <input type="text" id="motdInput" placeholder="e.g. Server maintenance scheduled tonight..." style="flex: 1;">
          <button class="btn-primary btn-sm" onclick="saveMotd()">Save Announcement</button>
          <button class="btn-primary btn-sm" style="background: #374151;" onclick="clearMotd()">Clear Announcement</button>
        </div>
      </div>
    </div>

    <!-- Backups Management -->
    <div class="card" style="margin-bottom: 24px;">
      <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px; flex-wrap: wrap; gap: 8px;">
        <div>
          <h2>Database Backups</h2>
          <small style="color: var(--text-muted); font-size: 0.8rem;">Automatic nightly backup runs at 04:00 local time. The newest 14 backup files are retained.</small>
        </div>
        <div style="display: flex; gap: 8px;">
          <button class="btn-success btn-sm" onclick="triggerBackup()">Back Up Now</button>
          <button class="btn-primary btn-sm" onclick="loadBackups()">Refresh List</button>
        </div>
      </div>

      <div class="table-wrap" style="max-height: 280px; margin-bottom: 16px;">
        <table>
          <thead>
            <tr>
              <th>Backup File</th>
              <th>Date / Time</th>
              <th>Size</th>
            </tr>
          </thead>
          <tbody id="backupsTableBody">
            <tr><td colspan="3" style="text-align: center; color: var(--text-muted);">Loading backups...</td></tr>
          </tbody>
        </table>
      </div>

      <!-- Safe Restore Instructions (Text Block - NOT a button) -->
      <div style="background: #13161e; border: 1px solid var(--border); border-left: 4px solid var(--warning); border-radius: 4px; padding: 14px;">
        <h4 style="color: var(--warning); margin-bottom: 6px; font-size: 0.95rem;">Safe Database Restore Procedure (Terminal Only)</h4>
        <p style="font-size: 0.85rem; color: var(--text-muted); margin-bottom: 10px;">
          Restoring an SQLite database while the server process is actively writing is unsafe and can corrupt data. Restoring is intentionally not a button. Perform these steps on the host machine:
        </p>
        <ol style="font-size: 0.85rem; margin-left: 20px; color: var(--text); line-height: 1.6;">
          <li><strong>Stop the server:</strong> Stop the server process (e.g. <code>systemctl stop tekken</code>, or press Ctrl+C if running in terminal).</li>
          <li><strong>Copy backup file:</strong> Copy your chosen backup file over the active database file:<br>
            <code style="background: #0f1117; padding: 2px 6px; border-radius: 3px; font-family: monospace;">cp backups/tekken-YYYYMMDD-HHMM.db tekken.db</code><br>
            <em>Important: Delete <code>tekken.db-wal</code> and <code>tekken.db-shm</code> files if present before restarting.</em>
          </li>
          <li><strong>Start the server:</strong> Start the server process again (e.g. <code>systemctl start tekken</code> or <code>python server.py</code>).</li>
        </ol>
      </div>
    </div>

    <!-- Data Patches Card -->
    <div class="card" style="margin-bottom: 24px;">
      <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px; flex-wrap: wrap; gap: 8px;">
        <div>
          <h2>Data Patches</h2>
          <small style="color: var(--text-muted); font-size: 0.8rem;">Publish and manage in-game table data patches without reinstalling the APK.</small>
        </div>
        <div style="display: flex; gap: 8px;">
          <button class="btn-primary btn-sm" onclick="loadPatches()">Refresh List</button>
          <button class="btn-danger btn-sm" onclick="disableAllPatches()">Disable All Patches</button>
        </div>
      </div>

      <div class="table-wrap" style="max-height: 280px; margin-bottom: 20px;">
        <table>
          <thead>
            <tr>
              <th style="width: 50px;">ID</th>
              <th style="width: 140px;">Created</th>
              <th>Note</th>
              <th>Files</th>
              <th style="width: 80px;">Min Build</th>
              <th style="width: 90px;">Status</th>
              <th style="width: 140px;">Actions</th>
            </tr>
          </thead>
          <tbody id="patchesTableBody">
            <tr><td colspan="7" style="text-align: center; color: var(--text-muted); padding: 16px;">Loading patches...</td></tr>
          </tbody>
        </table>
      </div>

      <!-- Publish Form -->
      <div style="background: rgba(0,0,0,0.2); padding: 16px; border-radius: 6px; border: 1px solid var(--border);">
        <h3 style="font-size: 0.95rem; margin-bottom: 12px; color: #fff;">Publish Table Patch</h3>
        <div style="display: grid; grid-template-columns: 1fr 1fr; gap: 14px; margin-bottom: 12px;">
          <div>
            <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Table Picker</label>
            <div style="display: flex; gap: 8px;">
              <select id="patchTablePicker" style="flex: 1;" onchange="updateDownloadCurrentLinks()">
                <option value="">-- Choose table --</option>
              </select>
              <a id="patchDownloadBaseLink" href="#" target="_blank" class="btn-primary btn-sm" style="display: inline-flex; align-items: center; text-decoration: none;">Base</a>
              <a id="patchDownloadActiveLink" href="#" target="_blank" class="btn-primary btn-sm" style="display: inline-flex; align-items: center; text-decoration: none; background: #374151;">Active</a>
            </div>
            <small style="font-size: 0.75rem; color: var(--text-muted); display: block; margin-top: 4px;">Download current table (base or active) to edit.</small>
          </div>
          <div>
            <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Edited JSON File</label>
            <input type="file" id="patchFileInput" accept=".json" style="width: 100%;">
          </div>
        </div>

        <div style="display: grid; grid-template-columns: 2fr 100px; gap: 14px; margin-bottom: 14px;">
          <div>
            <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Note (max 200 chars)</label>
            <input type="text" id="patchNoteInput" maxlength="200" placeholder="e.g. Balance adjustments, store prices..." style="width: 100%;">
          </div>
          <div>
            <label style="font-size: 0.8rem; color: var(--text-muted); display: block; margin-bottom: 4px;">Min Build</label>
            <input type="number" id="patchMinBuildInput" min="0" value="2" style="width: 100%;">
          </div>
        </div>

        <div style="display: flex; justify-content: flex-end; gap: 8px;">
          <button class="btn-success btn-sm" id="patchPublishBtn" onclick="submitPatchPublish()">Publish</button>
        </div>

        <div id="patchWarningsContainer" style="display: none; margin-top: 14px; background: rgba(245, 158, 11, 0.1); border: 1px solid var(--warning); border-radius: 4px; padding: 12px;">
          <h4 style="color: var(--warning); margin-bottom: 6px; font-size: 0.85rem;">Publish Warnings</h4>
          <ul id="patchWarningsList" style="font-size: 0.8rem; color: var(--text); margin-left: 20px; line-height: 1.4;"></ul>
        </div>
      </div>
    </div>

    <!-- Read-Only Settings View -->
    <div class="card">
      <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px;">
        <div>
          <h2>Server Limits &amp; Configuration</h2>
          <small style="color: var(--text-muted); font-size: 0.8rem;">Read-only view of runtime limits and protection thresholds.</small>
        </div>
        <button class="btn-primary btn-sm" onclick="loadSettings()">Refresh</button>
      </div>

      <div class="table-wrap">
        <table>
          <thead>
            <tr>
              <th>Setting / Constant</th>
              <th>Current Value</th>
              <th>Description</th>
            </tr>
          </thead>
          <tbody id="settingsTableBody">
            <tr><td><code>RATE_PER_MIN</code></td><td style="color: var(--primary); font-weight: 600;" id="lim_RATE_PER_MIN">120</td><td>Maximum HTTP requests per IP per minute</td></tr>
            <tr><td><code>REGISTER_PER_HOUR</code></td><td style="color: var(--primary); font-weight: 600;" id="lim_REGISTER_PER_HOUR">10</td><td>New account registrations allowed per IP per hour</td></tr>
            <tr><td><code>NEW_ACCOUNTS_PER_DAY</code></td><td style="color: var(--primary); font-weight: 600;" id="lim_NEW_ACCOUNTS_PER_DAY">3</td><td>Maximum new accounts per IP before burst flag trigger</td></tr>
            <tr><td><code>MAX_DAILY_FIGHTS</code></td><td style="color: var(--primary); font-weight: 600;" id="lim_MAX_DAILY_FIGHTS">30</td><td>Maximum fight starts allowed per account per calendar day</td></tr>
            <tr><td><code>DEFENDER_DAILY_LOSS_CAP</code></td><td style="color: var(--primary); font-weight: 600;" id="lim_DEFENDER_DAILY_LOSS_CAP">100.0</td><td>Maximum rating points a defending Dojo can lose in a 24h window</td></tr>
            <tr><td><code>MIN_ROUND_S</code></td><td style="color: var(--primary); font-weight: 600;" id="lim_MIN_ROUND_S">20</td><td>Minimum expected fight round duration in seconds (speed hack threshold)</td></tr>
            <tr><td><code>FIGHT_EXPIRY_S</code></td><td style="color: var(--primary); font-weight: 600;" id="lim_FIGHT_EXPIRY_S">900</td><td>Fight session timeout in seconds (15 minutes) before auto-expiration</td></tr>
            <tr><td><code>SESSION_TTL_S</code></td><td style="color: var(--primary); font-weight: 600;" id="lim_SESSION_TTL_S">2592000</td><td>Login session token validity in seconds (30 days)</td></tr>
          </tbody>
        </table>
      </div>
    </div>
  </div>

  <!-- Tab 3: Server Logs Ring Buffer -->
  <div id="viewLogs" style="display: none;">
    <div class="card">
      <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px; flex-wrap: wrap; gap: 8px;">
        <div style="display: flex; align-items: center; gap: 10px;">
          <h2>Server Logs</h2>
          <span class="badge badge-reviewed">Ring buffer: last 500 lines in memory</span>
        </div>
        <div style="display: flex; gap: 8px; align-items: center;">
          <label style="font-size: 0.85rem; color: var(--text-muted);">Level Filter:</label>
          <select id="logLevelSelect" onchange="loadLogs()">
            <option value="">All Levels</option>
            <option value="info">Info</option>
            <option value="warn">Warn</option>
            <option value="error">Error</option>
          </select>
          <button class="btn-primary btn-sm" onclick="loadLogs()">Refresh Logs</button>
        </div>
      </div>

      <div class="table-wrap" style="max-height: 540px; margin-bottom: 12px;">
        <table>
          <thead>
            <tr>
              <th style="width: 160px;">Time</th>
              <th style="width: 80px;">Level</th>
              <th>Message</th>
            </tr>
          </thead>
          <tbody id="logsTableBody">
            <tr><td colspan="3" style="text-align: center; color: var(--text-muted);">Loading logs...</td></tr>
          </tbody>
        </table>
      </div>
      <div style="font-size: 0.75rem; color: var(--text-muted);">
        Privacy note: Request bodies, tokens, and Authorization headers are never logged. Method, path without query string, and status only.
      </div>
    </div>
  </div>

  <!-- Tab 4: Seasons -->
  <div id="viewSeasons" style="display: none;">
    <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 16px;">
      <h2>Ranked Seasons Management</h2>
      <div style="display: flex; gap: 8px;">
        <button class="btn-primary btn-sm" onclick="loadSeasons()">Refresh</button>
        <button class="btn-danger btn-sm" onclick="closeSeasonNow()">Close Active Season Now</button>
      </div>
    </div>

    <!-- Current Season Summary Tile -->
    <div class="card" style="margin-bottom: 24px; padding: 16px;">
      <h3 style="margin-bottom: 8px; font-size: 1.1rem; color: #fff;">Current Season</h3>
      <div id="seasonCurrentInfo" style="line-height: 1.6;">Loading current season...</div>
    </div>

    <!-- Pre-reward Top 10 Report -->
    <div class="card" style="margin-bottom: 24px;">
      <div class="card-header" style="padding: 12px 16px; border-bottom: 1px solid var(--border);">
        <h3 style="font-size: 1rem; color: #fff;">Pre-Reward Top 10 Report (Active Season)</h3>
      </div>
      <div style="overflow-x: auto;">
        <table style="width: 100%; border-collapse: collapse; font-size: 0.85rem;">
          <thead>
            <tr style="border-bottom: 1px solid var(--border); text-align: left; background: #151820; color: var(--text-muted);">
              <th style="padding: 8px 12px;">Rank</th>
              <th style="padding: 8px 12px;">Player #</th>
              <th style="padding: 8px 12px;">Name</th>
              <th style="padding: 8px 12px;">Rating</th>
              <th style="padding: 8px 12px;">Attacks</th>
              <th style="padding: 8px 12px;">Distinct Opps</th>
              <th style="padding: 8px 12px;">Wins</th>
              <th style="padding: 8px 12px;">Flags</th>
              <th style="padding: 8px 12px;">Hold</th>
              <th style="padding: 8px 12px;">Action</th>
            </tr>
          </thead>
          <tbody id="seasonsTop10Body">
            <tr><td colspan="10" style="text-align: center; color: var(--text-muted); padding: 16px;">Loading...</td></tr>
          </tbody>
        </table>
      </div>
    </div>

    <!-- Past Seasons -->
    <div class="card">
      <div class="card-header" style="padding: 12px 16px; border-bottom: 1px solid var(--border);">
        <h3 style="font-size: 1rem; color: #fff;">Past Seasons</h3>
      </div>
      <div style="overflow-x: auto;">
        <table style="width: 100%; border-collapse: collapse; font-size: 0.85rem;">
          <thead>
            <tr style="border-bottom: 1px solid var(--border); text-align: left; background: #151820; color: var(--text-muted);">
              <th style="padding: 8px 12px;">Season</th>
              <th style="padding: 8px 12px;">Name</th>
              <th style="padding: 8px 12px;">Action</th>
            </tr>
          </thead>
          <tbody id="seasonsPastBody">
            <tr><td colspan="3" style="text-align: center; color: var(--text-muted); padding: 16px;">Loading...</td></tr>
          </tbody>
        </table>
      </div>
    </div>
  </div>

  <!-- Tab 5: Cups -->
  <div id="viewCups" style="display: none;">
    <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 16px;">
      <h2>Weekly Dojo Cups Management</h2>
      <div style="display: flex; gap: 8px;">
        <button class="btn-primary btn-sm" onclick="loadCups()">Refresh</button>
      </div>
    </div>

    <!-- Active Cup Card -->
    <div class="card" style="margin-bottom: 24px; padding: 16px;">
      <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 8px;">
        <h3 style="font-size: 1.1rem; color: #fff;">Active / Upcoming Cup</h3>
        <div id="activeCupActions" style="display: flex; gap: 8px;"></div>
      </div>
      <div id="activeCupInfo" style="line-height: 1.6;">Loading cup...</div>
    </div>

    <!-- Create Cup From Template Form -->
    <div class="card" style="margin-bottom: 24px;">
      <div class="card-header" style="padding: 12px 16px; border-bottom: 1px solid var(--border);">
        <h3 style="font-size: 1rem; color: #fff;">Create Tournament from Template</h3>
      </div>
      <div style="padding: 16px; display: flex; gap: 12px; align-items: center; flex-wrap: wrap;">
        <label style="font-size: 0.85rem; color: var(--text-muted);">Template:</label>
        <select id="cupTemplateSelect" style="min-width: 220px;"></select>
        <button class="btn-primary btn-sm" onclick="createCupFromTemplate()">Create Cup</button>
      </div>
    </div>

    <!-- Recent Cups Table -->
    <div class="card" style="margin-bottom: 24px;">
      <div class="card-header" style="padding: 12px 16px; border-bottom: 1px solid var(--border);">
        <h3 style="font-size: 1rem; color: #fff;">Recent Tournaments</h3>
      </div>
      <div style="overflow-x: auto;">
        <table style="width: 100%; border-collapse: collapse; font-size: 0.85rem;">
          <thead>
            <tr style="border-bottom: 1px solid var(--border); text-align: left; background: #151820; color: var(--text-muted);">
              <th style="padding: 8px 12px;">ID</th>
              <th style="padding: 8px 12px;">Name</th>
              <th style="padding: 8px 12px;">Status</th>
              <th style="padding: 8px 12px;">Starts (Berlin)</th>
              <th style="padding: 8px 12px;">Ends (Berlin)</th>
              <th style="padding: 8px 12px;">Size</th>
              <th style="padding: 8px 12px;">Actions</th>
            </tr>
          </thead>
          <tbody id="cupsTableBody">
            <tr><td colspan="7" style="text-align: center; color: var(--text-muted); padding: 16px;">Loading cups...</td></tr>
          </tbody>
        </table>
      </div>
    </div>
  </div>

  <!-- Tab 6: VS Matches -->
  <div id="viewSaves" style="display: none;">
    <div class="card" style="margin-bottom: 24px;">
      <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 16px; gap: 12px; flex-wrap: wrap;">
        <div>
          <h2>Cloud Saves</h2>
          <div style="font-size: 0.85rem; color: var(--text-muted);">Every account with a save on the server. Open one to view, edit, upload, copy, restore or delete its save.</div>
        </div>
        <div style="display: flex; gap: 8px;">
          <input type="text" id="savesSearchInput" placeholder="Login name, name, #123 or ID" style="min-width: 220px;" onkeydown="if(event.key==='Enter')loadSavesList()">
          <button class="btn-primary btn-sm" onclick="loadSavesList()">Search</button>
        </div>
      </div>
      <div class="table-wrap" style="max-height: 600px;">
        <table>
          <thead>
            <tr><th>Player</th><th>Login</th><th>Name</th><th>Rev</th><th>Level</th><th>Coins (SC)</th><th>XP (XC)</th><th>Fighters</th><th>Size</th><th>Last upload</th><th></th></tr>
          </thead>
          <tbody id="savesListBody"><tr><td colspan="11">Loading...</td></tr></tbody>
        </table>
      </div>
    </div>
  </div>

  <div id="saveEditorOverlay" style="display: none; position: fixed; inset: 0; background: rgba(0,0,0,0.7); z-index: 1000; padding: 24px; box-sizing: border-box;">
    <div class="card" style="max-width: 1000px; margin: 0 auto; height: 100%; display: flex; flex-direction: column; box-sizing: border-box;">
      <div style="display: flex; justify-content: space-between; align-items: center; gap: 8px; flex-wrap: wrap; margin-bottom: 8px;">
        <h3 id="saveEditorTitle" style="color: #fff; font-size: 1rem;">Save</h3>
        <div style="display: flex; gap: 8px;">
          <button class="btn-sm" onclick="downloadSaveText()">Download</button>
          <button class="btn-warning btn-sm" id="saveEditorSaveBtn" onclick="saveRawJson()">Save as new revision</button>
          <button class="btn-sm" onclick="closeSaveEditor()">Close</button>
        </div>
      </div>
      <div style="font-size: 0.8rem; color: var(--text-muted); margin-bottom: 8px;">Raw player.json. Saving keeps the account's playFabId; the player gets it at the next game start.</div>
      <textarea id="saveEditorText" spellcheck="false" style="flex: 1; width: 100%; box-sizing: border-box; font-family: monospace; font-size: 12px; background: #0b0f17; color: #e5e7eb; border: 1px solid #333; padding: 8px;"></textarea>
    </div>
  </div>

  <div id="viewVs" style="display: none;">
    <div class="card" style="margin-bottom: 24px;">
      <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 16px;">
        <div>
          <h2>VS Matches</h2>
          <div style="font-size: 0.85rem; color: var(--text-muted);">Last 50 online VS matches and dispute moderation</div>
        </div>
        <button class="btn-primary btn-sm" onclick="loadVsMatches()">Refresh VS Matches</button>
      </div>

      <div class="table-wrap">
        <table>
          <thead>
            <tr>
              <th style="padding: 8px 12px;">ID</th>
              <th style="padding: 8px 12px;">Players</th>
              <th style="padding: 8px 12px;">Status</th>
              <th style="padding: 8px 12px;">Frames (H/G)</th>
              <th style="padding: 8px 12px;">Winner</th>
              <th style="padding: 8px 12px;">Rating Changes</th>
              <th style="padding: 8px 12px;">Dispute Flag</th>
              <th style="padding: 8px 12px;">Actions</th>
            </tr>
          </thead>
          <tbody id="vsMatchesBody">
            <tr><td colspan="8" style="text-align: center; color: var(--text-muted); padding: 16px;">Loading VS matches...</td></tr>
          </tbody>
        </table>
      </div>
    </div>
  </div>

<script>
  function esc(s) {
    if (s === null || s === undefined) return '';
    return String(s)
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;')
      .replace(/'/g, '&#039;');
  }

  function showMessage(msg, isError) {
    const b = document.getElementById('banner');
    b.className = 'msg-banner ' + (isError ? 'msg-error' : 'msg-success');
    b.textContent = msg;
    b.style.display = 'block';
    setTimeout(() => { b.style.display = 'none'; }, 5000);
  }

  async function apiGet(url) {
    const res = await fetch(url);
    if (res.status === 401) {
      window.location.href = '/admin/login';
      return;
    }
    if (!res.ok) {
      const err = await res.json().catch(() => ({}));
      throw new Error(err.error || ('HTTP ' + res.status));
    }
    return await res.json();
  }

  async function apiPost(url, body) {
    const res = await fetch(url, {
      method: 'POST',
      headers: {
        'Content-Type': 'application/json',
        'X-Admin': '1'
      },
      body: JSON.stringify(body)
    });
    if (res.status === 401) {
      window.location.href = '/admin/login';
      return;
    }
    if (!res.ok) {
      const err = await res.json().catch(() => ({}));
      throw new Error(err.error || ('HTTP ' + res.status));
    }
    return await res.json();
  }

  async function logoutAdmin() {
    try {
      await apiPost('/admin/api/logout', {});
    } catch (e) {}
    window.location.href = '/admin/login';
  }

  let currentAccountId = null;
  let currentPlayerPage = 1;
  let totalPlayerPages = 1;

  async function loadPlayers(page) {
    try {
      const q = document.getElementById('playerSearchInput').value.trim();
      const sort = document.getElementById('playerSortSelect').value;
      const p = page || currentPlayerPage || 1;
      const url = '/admin/api/players?q=' + encodeURIComponent(q) + '&sort=' + encodeURIComponent(sort) + '&page=' + p;
      const data = await apiGet(url);

      currentPlayerPage = data.page || 1;
      totalPlayerPages = data.pages || 1;

      document.getElementById('pageInfo').textContent = `Page ${data.page} of ${data.pages} (${data.total} players)`;
      document.getElementById('prevPageBtn').disabled = currentPlayerPage <= 1;
      document.getElementById('nextPageBtn').disabled = currentPlayerPage >= totalPlayerPages;

      const tbody = document.getElementById('playersTableBody');
      const list = data.players || [];
      if (list.length === 0) {
        tbody.innerHTML = '<tr><td colspan="6" style="text-align: center; color: var(--text-muted);">No players found</td></tr>';
        return;
      }

      let html = '';
      for (const pl of list) {
        const isBanned = pl.status === 'banned';
        const isFlagged = pl.status === 'flagged';
        let stBadge = '<span class="badge badge-ok">OK</span>';
        if (isBanned) {
          stBadge = '<span class="badge badge-banned">BANNED</span>';
        } else if (isFlagged) {
          stBadge = '<span class="badge badge-flagged">FLAGGED</span>';
        }
        const lastSeenStr = pl.last_seen ? new Date(pl.last_seen * 1000).toLocaleString() : 'Never';
        const pNo = pl.player_number || ('#' + pl.player_no);
        html += `<tr>
          <td><button class="link-btn" onclick="openAccount('${esc(pl.id)}')"><strong>${esc(pNo)}</strong></button></td>
          <td><strong>${esc(pl.name || 'Unknown')}</strong>${pl.login_name ? ' <small style="color: var(--text-muted);">login: ' + esc(pl.login_name) + '</small>' : ''}</td>
          <td style="color: #60a5fa; font-weight: 600;">${esc(Math.round(pl.rating || 1000))}</td>
          <td>${stBadge}</td>
          <td><small>${esc(lastSeenStr)}</small></td>
          <td><button class="btn-primary btn-sm" onclick="openAccount('${esc(pl.id)}')">Inspect</button></td>
        </tr>`;
      }
      tbody.innerHTML = html;
    } catch (e) {
      showMessage('Failed to load players: ' + e.message, true);
    }
  }

  function triggerPlayerSearch() {
    currentPlayerPage = 1;
    loadPlayers(1);
  }

  function changePage(delta) {
    const target = currentPlayerPage + delta;
    if (target >= 1 && target <= totalPlayerPages) {
      loadPlayers(target);
    }
  }

  function searchFromHeader() {
    const val = document.getElementById('searchInput').value.trim();
    if (val) {
      if (activeTab !== 'dashboard') switchTab('dashboard');
      openAccount(val);
      document.getElementById('playerSearchInput').value = val;
      triggerPlayerSearch();
    }
  }

  let currentFlagKind = '';

  async function loadFlags() {
    try {
      const select = document.getElementById('flagKindSelect');
      const kind = select ? select.value : currentFlagKind;
      currentFlagKind = kind;
      const url = '/admin/api/flags' + (kind ? ('?kind=' + encodeURIComponent(kind)) : '');
      const data = await apiGet(url);

      if (select && data.kinds) {
        let opts = '<option value="">All Kinds</option>';
        for (const k of data.kinds) {
          const sel = k === currentFlagKind ? ' selected' : '';
          opts += `<option value="${esc(k)}"${sel}>${esc(k)}</option>`;
        }
        select.innerHTML = opts;
      }

      const tbody = document.getElementById('flagsTableBody');
      const grouped = data.grouped || data.groups || [];
      if (grouped.length === 0) {
        tbody.innerHTML = '<tr><td colspan="6" style="text-align: center; color: var(--text-muted);">No flags recorded</td></tr>';
        return;
      }

      let html = '';
      for (const g of grouped) {
        const isBanned = g.account_status === 'banned';
        const isFlagged = g.account_status === 'flagged';
        let stBadge = '<span class="badge badge-ok">OK</span>';
        if (isBanned) stBadge = '<span class="badge badge-banned">BANNED</span>';
        else if (isFlagged) stBadge = '<span class="badge badge-flagged">FLAGGED</span>';

        const pNo = g.player_no !== undefined ? '#' + g.player_no : '';
        const newestStr = g.newest_at ? new Date(g.newest_at * 1000).toLocaleString() : '';

        // Account header row
        html += `<tr style="background: #181d29; border-top: 2px solid var(--border);">
          <td colspan="6" style="padding: 10px;">
            <div style="display: flex; justify-content: space-between; align-items: center; flex-wrap: wrap; gap: 8px;">
              <div>
                <button class="link-btn" onclick="openAccount('${esc(g.account_id)}')" style="font-weight: 700; font-size: 0.95rem;">
                  ${esc(g.name || 'Unknown')} <small style="color: var(--text-muted);">(${esc(pNo)})</small>
                </button>
                <span style="margin-left: 8px;">${stBadge}</span>
              </div>
              <div style="display: flex; align-items: center; gap: 8px; flex-wrap: wrap;">
                <span class="badge badge-unreviewed">${esc(g.unreviewed_count)} pending</span>
                <span class="badge badge-reviewed">${esc(g.count)} total</span>
                <small style="color: var(--text-muted);">Newest: ${esc(newestStr)}</small>
                <button class="btn-danger btn-sm" onclick="promptBanAccount('${esc(g.account_id)}')">Ban</button>
                <button class="btn-warning btn-sm" onclick="shadowBanAccount('${esc(g.account_id)}', true)">Shadow Ban</button>
                <button class="btn-primary btn-sm" onclick="promptBulkVoid('${esc(g.account_id)}')">Bulk Void</button>
              </div>
            </div>
          </td>
        </tr>`;

        // Flag rows for this account
        for (const f of g.flags) {
          const dtStr = typeof f.detail === 'object' ? JSON.stringify(f.detail) : String(f.detail || '');
          const dateStr = f.at ? new Date(f.at * 1000).toLocaleString() : '';
          const isRev = !!f.reviewed;
          const statusBadge = isRev ? '<span class="badge badge-reviewed">Reviewed</span>' : '<span class="badge badge-unreviewed">Pending</span>';
          const reviewBtn = isRev ? '' : `<button class="btn-warning btn-sm" onclick="reviewFlag(${f.id || f.flag_id})">Review</button>`;
          const voidBtn = f.fight_id ? `<button class="btn-danger btn-sm" onclick="voidFight(${f.fight_id})">Void #${f.fight_id}</button>` : '';

          html += `<tr>
            <td style="padding-left: 18px;">#${esc(f.id || f.flag_id)}</td>
            <td><code>${esc(f.kind)}</code></td>
            <td style="max-width: 160px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap;" title="${esc(dtStr)}">${esc(dtStr)}</td>
            <td><small>${esc(dateStr)}</small></td>
            <td>${statusBadge}</td>
            <td style="white-space: nowrap;">
              <div style="display: flex; gap: 4px; flex-wrap: wrap;">
                ${reviewBtn}
                <button class="btn-danger btn-sm" onclick="promptBanAccount('${esc(f.account_id)}')">Ban</button>
                <button class="btn-warning btn-sm" onclick="shadowBanAccount('${esc(f.account_id)}', true)">Shadow Ban</button>
                ${voidBtn}
              </div>
            </td>
          </tr>`;
        }
      }
      tbody.innerHTML = html;
    } catch (e) {
      showMessage('Failed to load flags: ' + e.message, true);
    }
  }

  async function loadSuspiciousPairs() {
    try {
      const data = await apiGet('/admin/api/suspicious-pairs?days=7');
      const tbody = document.getElementById('pairsTableBody');
      if (!tbody) return;
      const pairs = data.pairs || [];
      if (pairs.length === 0) {
        tbody.innerHTML = '<tr><td colspan="5" style="text-align: center; color: var(--text-muted);">No suspicious pairs found (&gt;10 fights in 7 days)</td></tr>';
        return;
      }
      let html = '';
      for (const p of pairs) {
        const a1 = p.account1 || {};
        const a2 = p.account2 || {};
        html += `<tr>
          <td>
            <button class="link-btn" onclick="openAccount('${esc(a1.id)}')">
              <strong>${esc(a1.name || 'Unknown')}</strong> <small style="color: var(--text-muted);">(${esc(a1.player_number || a1.id)})</small>
            </button>
          </td>
          <td>
            <button class="link-btn" onclick="openAccount('${esc(a2.id)}')">
              <strong>${esc(a2.name || 'Unknown')}</strong> <small style="color: var(--text-muted);">(${esc(a2.player_number || a2.id)})</small>
            </button>
          </td>
          <td style="font-weight: 700; color: #f87171;">${esc(p.total_fights)}</td>
          <td><code>${esc(p.win_split)}</code> <small style="color: var(--text-muted);">(${esc(a1.wins)} vs ${esc(a2.wins)})</small></td>
          <td>
            <div style="display: flex; gap: 4px; flex-wrap: wrap;">
              <button class="btn-warning btn-sm" onclick="promptBulkVoid('${esc(a1.id)}')">Void ${esc(a1.name)}'s Wins</button>
              <button class="btn-warning btn-sm" onclick="promptBulkVoid('${esc(a2.id)}')">Void ${esc(a2.name)}'s Wins</button>
            </div>
          </td>
        </tr>`;
      }
      tbody.innerHTML = html;
    } catch (e) {
      console.error('Failed to load suspicious pairs:', e);
    }
  }

  async function loadBursts() {
    try {
      const data = await apiGet('/admin/api/bursts');
      const infoEl = document.getElementById('burstsSummaryInfo');
      if (infoEl) {
        infoEl.textContent = `7-Day Hourly Avg: ${data.hourly_avg} accounts/h | Threshold: ${data.threshold} accounts/h (3x avg) | Aggregated counts only (No IPs)`;
      }
      const tbody = document.getElementById('burstsTableBody');
      if (!tbody) return;
      const hours = data.hours || [];
      if (hours.length === 0) {
        tbody.innerHTML = '<tr><td colspan="4" style="text-align: center; color: var(--text-muted);">No account creation data</td></tr>';
        return;
      }
      let html = '';
      for (const h of hours) {
        const isFlagged = !!h.flagged;
        const stBadge = isFlagged ? '<span class="badge badge-banned">BURST FLAGGED</span>' : '<span class="badge badge-ok">Normal</span>';
        const cntStyle = isFlagged ? 'font-weight: 700; color: #f87171;' : '';
        html += `<tr>
          <td>${esc(h.hour)}</td>
          <td style="${cntStyle}">${esc(h.count)}</td>
          <td>${esc(data.threshold)}</td>
          <td>${stBadge}</td>
        </tr>`;
      }
      tbody.innerHTML = html;
    } catch (e) {
      console.error('Failed to load bursts:', e);
    }
  }

  function promptBanAccount(accId) {
    openAccount(accId).then(() => {
      toggleBanForm(true);
    });
  }

  async function promptBulkVoid(accId) {
    const daysStr = prompt('Void all wins of this account against others in the last N days (refunds victims).\nEnter number of days:', '7');
    if (!daysStr) return;
    const days = parseInt(daysStr, 10);
    if (isNaN(days) || days <= 0) {
      showMessage('Invalid number of days', true);
      return;
    }
    if (!confirm(`Are you sure you want to void ALL wins of this account in the last ${days} days? This will reverse ratings for all affected victims in one transaction.`)) return;
    try {
      const res = await apiPost('/admin/api/fights/bulk-void', { account_id: accId, days: days });
      showMessage(`Successfully voided ${res.count || 0} fight(s) and refunded ratings`, false);
      if (currentAccountId) openAccount(currentAccountId);
      loadFlags();
      loadSuspiciousPairs();
    } catch (e) {
      showMessage('Bulk void failed: ' + e.message, true);
    }
  }

  async function promptDeleteAccount(accId, playerNo) {
    const confirmNo = prompt(`WARNING: GDPR Account Deletion is permanent!\nRemoves accounts, players, devices, sessions, admin notes, name history, and dojo.\nOther players' fight history will be preserved as 'Deleted player'.\n\nTo confirm, type the player number (${playerNo}):`);
    if (!confirmNo) return;
    try {
      await apiPost('/admin/api/account/delete', { account_id: accId, confirm_player_no: confirmNo.trim() });
      showMessage(`Account #${playerNo} permanently deleted (GDPR compliant)`, false);
      document.getElementById('accountPlaceholder').style.display = 'block';
      document.getElementById('accountContent').style.display = 'none';
      currentAccountId = null;
      loadPlayers(currentPlayerPage);
      loadFlags();
      loadDashboard();
      loadSuspiciousPairs();
      loadBursts();
    } catch (e) {
      showMessage('Delete account failed: ' + e.message, true);
    }
  }

  async function reviewFlag(flagId) {
    try {
      await apiPost('/admin/api/flag/review', { flag_id: flagId });
      showMessage('Flag #' + flagId + ' marked as reviewed', false);
      loadFlags();
      if (currentAccountId) openAccount(currentAccountId);
    } catch (e) {
      showMessage('Error reviewing flag: ' + e.message, true);
    }
  }

  async function searchAccount() {
    searchFromHeader();
  }

  async function openAccount(accId) {
    try {
      const data = await apiGet('/admin/api/account?id=' + encodeURIComponent(accId));
      currentAccountId = data.id || accId;
      loadAccountSaves(currentAccountId);
      document.getElementById('accountPlaceholder').style.display = 'none';
      document.getElementById('accountContent').style.display = 'block';

      // Actions bar
      const isBanned = data.status === 'banned';
      const isFlagged = data.status === 'flagged';
      let actionsHtml = '<div style="display: flex; flex-wrap: wrap; gap: 8px; align-items: center; width: 100%;">';
      if (isBanned) {
        actionsHtml += `<button class="btn-success" onclick="unbanAccount('${esc(data.id)}')">Unban Account</button>`;
      } else {
        actionsHtml += `<button class="btn-danger" onclick="toggleBanForm()">Ban Player</button>`;
      }
      if (isFlagged) {
        actionsHtml += `<button class="btn-success btn-sm" onclick="shadowBanAccount('${esc(data.id)}', false)">Lift Shadow Ban</button>`;
      } else if (!isBanned) {
        actionsHtml += `<button class="btn-warning btn-sm" onclick="shadowBanAccount('${esc(data.id)}', true)">Shadow Ban</button>`;
      }
      actionsHtml += `<button class="btn-warning btn-sm" onclick="renameAccount('${esc(data.id)}')">Reset Name</button>`;
      actionsHtml += `<button class="btn-primary btn-sm" onclick="toggleResetRatingForm()">Reset Rating</button>`;
      actionsHtml += `<button class="btn-danger btn-sm" onclick="revokeSessions()">Revoke All Sessions</button>`;
      actionsHtml += `<button class="btn-warning btn-sm" onclick="promptBulkVoid('${esc(data.id)}')">Void All Wins (Bulk)</button>`;
      actionsHtml += `<button class="btn-danger btn-sm" onclick="promptDeleteAccount('${esc(data.id)}', ${data.player_no || 0})">Delete Account (GDPR)</button>`;
      actionsHtml += '</div>';

      // Collapsible Ban Form
      actionsHtml += `
      <div id="banFormBox" style="display: none; margin-top: 10px; padding: 12px; background: #13161e; border: 1px solid var(--border); border-radius: 4px; width: 100%;">
        <h4 style="font-size: 0.9rem; margin-bottom: 8px; color: var(--danger-btn);">Ban Player</h4>
        <div style="display: flex; flex-wrap: wrap; gap: 8px; margin-bottom: 8px;">
          <select id="banReasonCode" style="min-width: 140px;">
            <option value="cheating">cheating</option>
            <option value="win_trading">win_trading</option>
            <option value="abuse">abuse</option>
            <option value="multi_accounting">multi_accounting</option>
            <option value="other" selected>other</option>
          </select>
          <select id="banLength" style="min-width: 120px;">
            <option value="1h">1h (1 hour)</option>
            <option value="1d">1d (1 day)</option>
            <option value="7d">7d (7 days)</option>
            <option value="30d">30d (30 days)</option>
            <option value="permanent" selected>permanent</option>
          </select>
          <input type="text" id="banReasonText" placeholder="Reason details..." style="flex: 1; min-width: 180px;">
        </div>
        <div style="display: flex; gap: 8px;">
          <button class="btn-danger btn-sm" onclick="submitBan('${esc(data.id)}')">Confirm Ban</button>
          <button class="btn-sm" style="background: #2a3040; color: #fff;" onclick="toggleBanForm(false)">Cancel</button>
        </div>
      </div>
      `;

      // Collapsible Reset Rating Form
      actionsHtml += `
      <div id="resetRatingBox" style="display: none; margin-top: 10px; padding: 12px; background: #13161e; border: 1px solid var(--border); border-radius: 4px; width: 100%;">
        <h4 style="font-size: 0.9rem; margin-bottom: 8px; color: var(--primary-btn);">Reset Rating</h4>
        <div style="display: flex; flex-wrap: wrap; gap: 8px; margin-bottom: 8px;">
          <input type="number" id="resetRatingValue" placeholder="1000" value="1000" style="width: 110px;">
          <input type="text" id="resetRatingReason" placeholder="Reason (required)..." style="flex: 1; min-width: 180px;">
        </div>
        <div style="display: flex; gap: 8px;">
          <button class="btn-primary btn-sm" onclick="submitResetRating('${esc(data.id)}')">Apply Rating</button>
          <button class="btn-sm" style="background: #2a3040; color: #fff;" onclick="toggleResetRatingForm(false)">Cancel</button>
        </div>
      </div>
      `;

      if (isBanned && data.active_ban) {
        const ab = data.active_ban;
        const endsText = ab.ends ? new Date(ab.ends * 1000).toLocaleString() : 'Permanent';
        actionsHtml += `
        <div style="margin-top: 8px; padding: 8px 12px; background: #3b1313; border: 1px solid #7f1d1d; border-radius: 4px; font-size: 0.85rem; width: 100%;">
          <strong>Active Ban:</strong> ${esc(ab.reason_code)} (${esc(ab.reason_text || 'No text')}) &bull; Ends: ${esc(endsText)}
        </div>
        `;
      }
      document.getElementById('accountActions').innerHTML = actionsHtml;

      // Earlier names
      const elEarlier = document.getElementById('accountEarlierNames');
      if (data.earlier_names && data.earlier_names.length > 0) {
        elEarlier.innerHTML = '<strong>Earlier names:</strong> ' + data.earlier_names.map(esc).join(', ');
      } else {
        elEarlier.innerHTML = '<span style="color: var(--text-muted);">Earlier names: None</span>';
      }

      // Stats
      const statGrid = document.getElementById('accountStats');
      let statusBadge = '<span class="badge badge-ok">OK</span>';
      if (isBanned) {
        statusBadge = '<span class="badge badge-banned">BANNED</span>';
      } else if (isFlagged) {
        statusBadge = '<span class="badge badge-flagged">FLAGGED (SHADOW)</span>';
      }
      const pNoDisplay = data.player_number || ('#' + data.player_no);
      statGrid.innerHTML = `
        <div class="stat-box">
          <div class="stat-label">Player Name / No</div>
          <div class="stat-val">${esc(data.name)} <small style="font-size: 0.8rem; color: var(--text-muted); font-weight: normal;">(${esc(pNoDisplay)})</small></div>
        </div>
        <div class="stat-box">
          <div class="stat-label">Rating</div>
          <div class="stat-val" style="color: #60a5fa;">${esc(Math.round(data.rating))}</div>
        </div>
        <div class="stat-box">
          <div class="stat-label">Account Status</div>
          <div class="stat-val">${statusBadge}</div>
        </div>
        <div class="stat-box">
          <div class="stat-label">Account ID</div>
          <div class="stat-val" style="font-size: 0.85rem; font-family: monospace;">${esc(data.id)}</div>
        </div>
        <div class="stat-box">
          <div class="stat-label">Created</div>
          <div class="stat-val" style="font-size: 0.85rem;">${esc(data.created ? new Date(data.created * 1000).toLocaleString() : 'Unknown')}</div>
        </div>
        <div class="stat-box">
          <div class="stat-label">Last Seen</div>
          <div class="stat-val" style="font-size: 0.85rem;">${esc(data.last_seen ? new Date(data.last_seen * 1000).toLocaleString() : 'Never')}</div>
        </div>
        <div class="stat-box">
          <div class="stat-label">Attack (Wins / Fights)</div>
          <div class="stat-val">${esc(data.atk_wins)} / ${esc(data.atk_fights)} <small style="font-size: 0.75rem; color: var(--text-muted);">(${esc(data.atk_damage || 0)} dmg)</small></div>
        </div>
        <div class="stat-box">
          <div class="stat-label">Defense (Wins / Fights)</div>
          <div class="stat-val">${esc(data.def_wins)} / ${esc(data.def_fights)} <small style="font-size: 0.75rem; color: var(--text-muted);">(${esc(data.def_damage_taken || 0)} dmg)</small></div>
        </div>
        <div class="stat-box">
          <div class="stat-label">Power / Best Fighter</div>
          <div class="stat-val">${esc(data.power)} <small style="font-size: 0.8rem; color: var(--text-muted); font-weight: normal;">(${esc(data.best_fighter || 'None')})</small></div>
        </div>
        <div class="stat-box">
          <div class="stat-label">VS (Rating / W-L-Q)</div>
          <div class="stat-val">${esc(Math.round(data.vs_rating || 1000))} <small style="font-size: 0.8rem; color: var(--text-muted); font-weight: normal;">(${esc(data.vs_wins || 0)}W - ${esc(data.vs_losses || 0)}L - ${esc(data.vs_quits || 0)}Q)</small></div>
        </div>
        <div class="stat-box">
          <div class="stat-label">VS Quits</div>
          <div class="stat-val" style="${(data.vs_quits || 0) > 0 ? 'color: #f87171;' : ''}">${esc(data.vs_quits || 0)}</div>
        </div>
      `;

      // 30-Day Rating Chart
      const chartDiv = document.getElementById('accountRatingChart');
      if (data.rating_chart_svg) {
        chartDiv.innerHTML = data.rating_chart_svg;
      } else {
        chartDiv.innerHTML = '<div style="color: var(--text-muted); text-align: center; padding: 20px;">No rating history available</div>';
      }

      // Dojo Team
      const dojoTeam = data.dojo_team || {};
      const dojoHpEl = document.getElementById('accountDojoHp');
      dojoHpEl.textContent = `Total HP: ${dojoTeam.total_hp || 0}`;
      const dojoBody = document.getElementById('accountDojoBody');
      const fightersList = dojoTeam.fighters || [];
      if (fightersList.length === 0) {
        dojoBody.innerHTML = '<tr><td colspan="3" style="text-align: center; color: var(--text-muted);">No Dojo fighters configured</td></tr>';
      } else {
        let dHtml = '';
        for (const f of fightersList) {
          dHtml += `<tr>
            <td><strong>${esc(f.name || f.id)}</strong></td>
            <td>Level ${esc(f.level)}</td>
            <td>${esc(f.hp)} HP</td>
          </tr>`;
        }
        dojoBody.innerHTML = dHtml;
      }

      // Devices (first 8 chars only)
      const devBody = document.getElementById('accountDevicesBody');
      const devs = data.devices || [];
      if (devs.length === 0) {
        devBody.innerHTML = '<tr><td colspan="4" style="text-align: center; color: var(--text-muted);">No linked devices</td></tr>';
      } else {
        let dvHtml = '';
        for (const dv of devs) {
          const fs = dv.first_seen ? new Date(dv.first_seen * 1000).toLocaleString() : '';
          const ls = dv.last_seen ? new Date(dv.last_seen * 1000).toLocaleString() : '';
          const bBadge = dv.bound_by_recovery ? '<span class="badge badge-ok">Yes</span>' : '<span class="badge badge-reviewed">No</span>';
          dvHtml += `<tr>
            <td><code style="color: #60a5fa;">${esc(dv.device_hash || dv.short_hash)}</code></td>
            <td><small>${esc(fs)}</small></td>
            <td><small>${esc(ls)}</small></td>
            <td>${bBadge}</td>
          </tr>`;
        }
        devBody.innerHTML = dvHtml;
      }

      // Active Sessions
      const sessBody = document.getElementById('accountSessionsBody');
      const sessList = data.sessions || data.active_sessions || [];
      if (sessList.length === 0) {
        sessBody.innerHTML = '<tr><td colspan="2" style="text-align: center; color: var(--text-muted);">No active sessions</td></tr>';
      } else {
        let sHtml = '';
        for (const s of sessList) {
          const cr = s.created ? new Date(s.created * 1000).toLocaleString() : '';
          const ex = s.expires ? new Date(s.expires * 1000).toLocaleString() : '';
          sHtml += `<tr>
            <td><small>${esc(cr)}</small></td>
            <td><small>${esc(ex)}</small></td>
          </tr>`;
        }
        sessBody.innerHTML = sHtml;
      }

      // Admin Notes
      const notesBody = document.getElementById('accountNotesBody');
      const notesList = data.admin_notes || data.notes || [];
      if (notesList.length === 0) {
        notesBody.innerHTML = '<tr><td colspan="2" style="text-align: center; color: var(--text-muted);">No admin notes recorded</td></tr>';
      } else {
        let nHtml = '';
        for (const nt of notesList) {
          const ntDate = nt.at ? new Date(nt.at * 1000).toLocaleString() : '';
          nHtml += `<tr>
            <td style="width: 150px; white-space: nowrap;"><small style="color: var(--text-muted);">${esc(ntDate)}</small></td>
            <td>${esc(nt.text)}</td>
          </tr>`;
        }
        notesBody.innerHTML = nHtml;
      }

      // Account Flags
      const flagsBody = document.getElementById('accountFlagsBody');
      const flags = data.flags || [];
      if (flags.length === 0) {
        flagsBody.innerHTML = '<tr><td colspan="6" style="text-align: center; color: var(--text-muted);">No flags on this account</td></tr>';
      } else {
        let fHtml = '';
        for (const fl of flags) {
          const dtStr = typeof fl.detail === 'object' ? JSON.stringify(fl.detail) : String(fl.detail || '');
          const isRev = !!fl.reviewed;
          const sBadge = isRev ? '<span class="badge badge-reviewed">Reviewed</span>' : '<span class="badge badge-unreviewed">Pending</span>';
          const rBtn = isRev ? '' : `<button class="btn-warning btn-sm" onclick="reviewFlag(${fl.id})">Review</button>`;
          fHtml += `<tr>
            <td>${esc(fl.id)}</td>
            <td><code>${esc(fl.kind)}</code></td>
            <td style="max-width: 200px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap;" title="${esc(dtStr)}">${esc(dtStr)}</td>
            <td><small>${esc(fl.at ? new Date(fl.at * 1000).toLocaleString() : '')}</small></td>
            <td>${sBadge}</td>
            <td>${rBtn}</td>
          </tr>`;
        }
        flagsBody.innerHTML = fHtml;
      }

      // Account Fights
      const fightsBody = document.getElementById('fightsTableBody');
      const fights = data.fights || [];
      if (fights.length === 0) {
        fightsBody.innerHTML = '<tr><td colspan="7" style="text-align: center; color: var(--text-muted);">No rated fights found</td></tr>';
      } else {
        let fightsHtml = '';
        for (const f of fights) {
          const isAtk = f.attacker === data.id;
          const oppName = isAtk ? (f.defender_name || f.defender) : (f.attacker_name || f.attacker);
          const oppId = isAtk ? f.defender : f.attacker;
          const won = f.winner === data.id;
          const resultBadge = won ? '<span class="badge badge-ok">WIN</span>' : '<span class="badge badge-banned">LOSS</span>';
          const isVoided = f.status === 'voided';
          const statusBadge = isVoided ? '<span class="badge badge-voided">VOIDED</span>' : '<span class="badge badge-ok">OK</span>';
          const delta = f.rating_delta !== undefined ? f.rating_delta : 0;
          const deltaSign = delta > 0 ? '+' : '';
          const deltaColor = delta > 0 ? '#34d399' : (delta < 0 ? '#f87171' : 'inherit');
          const voidBtn = isVoided ? '' : `<button class="btn-danger btn-sm" onclick="voidFight(${f.id})">Void</button>`;

          fightsHtml += `<tr>
            <td><button class="link-btn" onclick="openFightDetailModal(${f.id})">#${esc(f.id)}</button></td>
            <td>
              <button class="link-btn" onclick="openAccount('${esc(oppId)}')">${esc(oppName || 'Opponent')}</button>
            </td>
            <td>${isAtk ? 'Attacker' : 'Defender'}</td>
            <td>${resultBadge}</td>
            <td style="font-weight: 600; color: ${deltaColor};">${deltaSign}${esc(Math.round(delta * 10) / 10)}</td>
            <td>${statusBadge}</td>
            <td>${voidBtn} <button class="btn-primary btn-sm" onclick="openFightDetailModal(${f.id})">Detail</button></td>
          </tr>`;
        }
        fightsBody.innerHTML = fightsHtml;
      }
    } catch (e) {
      showMessage('Failed to open account: ' + e.message, true);
    }
  }

  async function addAdminNote() {
    if (!currentAccountId) return;
    const input = document.getElementById('newNoteInput');
    const text = input.value.trim();
    if (!text) return;
    try {
      await apiPost('/admin/api/notes', { account_id: currentAccountId, text: text });
      input.value = '';
      showMessage('Admin note added successfully', false);
      openAccount(currentAccountId);
    } catch (e) {
      showMessage('Failed to add note: ' + e.message, true);
    }
  }

  async function loadAccountSaves(accId) {
    const info = document.getElementById('accountLoginInfo');
    const body = document.getElementById('accountSavesBody');
    try {
      const d = await apiGet('/admin/api/account/saves?id=' + encodeURIComponent(accId));
      const lg = d.login;
      info.textContent = lg
        ? ('Login name: ' + lg.name + ' | failed attempts: ' + lg.failed + ' | password changed: '
           + new Date(lg.pw_changed * 1000).toLocaleString())
        : 'No login name yet (device account).';
      if (d.current) info.textContent += ' | current save rev ' + d.current.rev;
      renderSaveSummary(d);
      body.innerHTML = (d.history || []).map(h =>
        `<tr><td>${esc(String(h.rev))}</td><td>${esc(h.kind)}</td><td>${esc(String(h.size))}</td>` +
        `<td>${esc(new Date(h.created * 1000).toLocaleString())}</td>` +
        `<td style="white-space: nowrap;"><button class="btn-sm" onclick="openSaveEditor(${Number(h.id)})">View</button> ` +
        `<button class="btn-sm" onclick="downloadSave(${Number(h.id)})">Download</button> ` +
        `<button class="btn-sm" onclick="restoreSave(${Number(h.id)})">Restore</button></td></tr>`
      ).join('') || '<tr><td colspan="5">No cloud saves.</td></tr>';
    } catch (e) {
      info.textContent = 'Saves: ' + e.message;
      body.innerHTML = '';
    }
  }

  const WALLET_NAMES = { SC: 'Coins', XC: 'XP', HC: 'Gems' };

  function renderSaveSummary(d) {
    const sumEl = document.getElementById('accountSaveSummary');
    const actions = document.getElementById('accountSaveActions');
    const walletEl = document.getElementById('accountWalletEdit');
    const has = !!d.current;
    for (const b of actions.querySelectorAll('button')) {
      const always = b.textContent.indexOf('Upload') === 0;
      b.disabled = !has && !always;
    }
    if (!has) {
      sumEl.textContent = 'No current cloud save.';
      walletEl.innerHTML = '';
      return;
    }
    const s = d.summary || {};
    const w = s.wallet || {};
    sumEl.innerHTML = `Level <strong>${esc(s.level)}</strong> | fighters <strong>${esc(s.fighters)}</strong>` +
      ` | rev ${esc(d.current.rev)}, ${esc(d.current.size)} bytes, uploaded ${esc(new Date(d.current.updated * 1000).toLocaleString())}` +
      ` | playFabId <code>${esc(s.playFabId)}</code>`;
    walletEl.innerHTML = Object.keys(w).map(k =>
      `<label style="font-size: 0.8rem; display: flex; flex-direction: column;">${esc(WALLET_NAMES[k] ? WALLET_NAMES[k] + ' (' + k + ')' : k)}` +
      `<input type="number" min="0" step="1" data-wallet="${esc(k)}" value="${esc(w[k])}" style="width: 110px;"></label>`
    ).join('') + (Object.keys(w).length ? '<button class="btn-warning btn-sm" onclick="saveWalletEdit()">Save wallet</button>' : '');
  }

  function openSaveAccount(accId) {
    switchTab('dashboard');
    openAccount(accId);
  }

  async function loadSavesList() {
    const body = document.getElementById('savesListBody');
    const q = document.getElementById('savesSearchInput').value.trim();
    try {
      const d = await apiGet('/admin/api/saves?q=' + encodeURIComponent(q));
      body.innerHTML = (d.saves || []).map(r =>
        `<tr><td><button class="link-btn" onclick="openSaveAccount('${esc(r.account_id)}')"><strong>#${esc(String(r.player_no).padStart(6, '0'))}</strong></button></td>` +
        `<td>${esc(r.login_name || '-')}</td><td>${esc(r.name || '')}</td><td>${esc(r.rev)}</td><td>${esc(r.level ?? '')}</td>` +
        `<td>${esc(r.coins ?? '')}</td><td>${esc(r.xp ?? '')}</td><td>${esc(r.fighters)}</td><td>${esc(r.size)}</td>` +
        `<td><small>${esc(new Date(r.updated * 1000).toLocaleString())}</small></td>` +
        `<td><button class="btn-primary btn-sm" onclick="openSaveAccount('${esc(r.account_id)}')">Open</button></td></tr>`
      ).join('') || '<tr><td colspan="11">No cloud saves found.</td></tr>';
    } catch (e) {
      body.innerHTML = '<tr><td colspan="11">' + esc(e.message) + '</td></tr>';
    }
  }

  let saveEditorHistoryId = null;
  let saveEditorRev = null;

  async function fetchSaveText(historyId) {
    let url = '/admin/api/account/save/view?id=' + encodeURIComponent(currentAccountId);
    if (historyId) url += '&history_id=' + historyId;
    return await apiGet(url);
  }

  async function openSaveEditor(historyId) {
    if (!currentAccountId) return;
    try {
      const d = await fetchSaveText(historyId);
      let text = d.text;
      try { text = JSON.stringify(JSON.parse(d.text), null, 2); } catch (e) {}
      saveEditorHistoryId = historyId;
      saveEditorRev = d.rev;
      document.getElementById('saveEditorTitle').textContent =
        (d.login_name || currentAccountId) + ' - save rev ' + d.rev + (historyId ? ' (history)' : ' (current)');
      document.getElementById('saveEditorText').value = text;
      document.getElementById('saveEditorSaveBtn').textContent = historyId ? 'Save as new current revision' : 'Save as new revision';
      document.getElementById('saveEditorOverlay').style.display = 'block';
    } catch (e) {
      showMessage('Could not load save: ' + e.message, true);
    }
  }

  function closeSaveEditor() {
    document.getElementById('saveEditorOverlay').style.display = 'none';
  }

  function downloadText(name, text) {
    const blob = new Blob([text], { type: 'application/json' });
    const a = document.createElement('a');
    a.href = URL.createObjectURL(blob);
    a.download = name;
    document.body.appendChild(a);
    a.click();
    setTimeout(() => { URL.revokeObjectURL(a.href); a.remove(); }, 1000);
  }

  function downloadSaveText() {
    downloadText('player-' + currentAccountId + '-rev' + saveEditorRev + '.json', document.getElementById('saveEditorText').value);
  }

  async function downloadSave(historyId) {
    if (!currentAccountId) return;
    try {
      const d = await fetchSaveText(historyId);
      downloadText('player-' + currentAccountId + '-rev' + d.rev + '.json', d.text);
    } catch (e) {
      showMessage('Download failed: ' + e.message, true);
    }
  }

  async function saveRawJson() {
    const text = document.getElementById('saveEditorText').value;
    try { JSON.parse(text); } catch (e) { showMessage('Not valid JSON: ' + e.message, true); return; }
    if (!confirm('Store this JSON as a new revision of the cloud save? The player gets it at their next game start.')) return;
    try {
      const res = await apiPost('/admin/api/account/save/edit', { account_id: currentAccountId, json: text });
      showMessage('Saved as revision ' + res.rev, false);
      closeSaveEditor();
      loadAccountSaves(currentAccountId);
    } catch (e) {
      showMessage('Save failed: ' + e.message, true);
    }
  }

  async function saveWalletEdit() {
    const wallet = {};
    for (const inp of document.querySelectorAll('#accountWalletEdit input[data-wallet]')) {
      const v = Number(inp.value);
      if (!Number.isInteger(v) || v < 0) { showMessage('Bad value for ' + inp.dataset.wallet, true); return; }
      wallet[inp.dataset.wallet] = v;
    }
    if (!confirm('Save these wallet values as a new revision? The player gets them at their next game start.')) return;
    try {
      const res = await apiPost('/admin/api/account/save/edit', { account_id: currentAccountId, wallet: wallet });
      showMessage('Wallet saved as revision ' + res.rev, false);
      loadAccountSaves(currentAccountId);
    } catch (e) {
      showMessage('Wallet edit failed: ' + e.message, true);
    }
  }

  function uploadSaveFile(input) {
    const f = input.files && input.files[0];
    input.value = '';
    if (!f || !currentAccountId) return;
    const reader = new FileReader();
    reader.onload = async () => {
      if (!confirm('Upload ' + f.name + ' (' + f.size + ' bytes) as this account\'s cloud save? Its playFabId is replaced with this account\'s.')) return;
      try {
        const res = await apiPost('/admin/api/account/save/upload', { account_id: currentAccountId, text: String(reader.result) });
        showMessage('Uploaded as revision ' + res.rev, false);
        loadAccountSaves(currentAccountId);
      } catch (e) {
        showMessage('Upload failed: ' + e.message, true);
      }
    };
    reader.readAsText(f);
  }

  async function copySaveTo() {
    if (!currentAccountId) return;
    const target = window.prompt('Copy this cloud save to which account? (login name, #player number or account ID)');
    if (!target) return;
    if (!confirm('Overwrite the cloud save of "' + target + '" with this one? Their current save stays in their history.')) return;
    try {
      const res = await apiPost('/admin/api/account/save/copy', { account_id: currentAccountId, target: target.trim() });
      showMessage('Copied: target is now at revision ' + res.rev, false);
    } catch (e) {
      showMessage('Copy failed: ' + e.message, true);
    }
  }

  async function deleteCloudSave() {
    if (!currentAccountId) return;
    if (!confirm('Delete the current cloud save? History stays restorable for 30 days. A logged-in phone uploads its own save again at its next start.')) return;
    try {
      await apiPost('/admin/api/account/save/delete', { account_id: currentAccountId });
      showMessage('Cloud save deleted', false);
      loadAccountSaves(currentAccountId);
    } catch (e) {
      showMessage('Delete failed: ' + e.message, true);
    }
  }

  async function restoreSave(historyId) {
    if (!currentAccountId) return;
    if (!confirm('Make this revision the current save? The player gets it at their next game start.')) return;
    try {
      const res = await apiPost('/admin/api/account/save/restore', { account_id: currentAccountId, history_id: historyId });
      showMessage('Restored as revision ' + res.rev, false);
      loadAccountSaves(currentAccountId);
    } catch (e) {
      showMessage('Restore failed: ' + e.message, true);
    }
  }

  async function issueResetCode() {
    if (!currentAccountId) return;
    if (!confirm('Create a one-time password reset code (valid 24 h)? Only give it to the verified owner.')) return;
    try {
      const res = await apiPost('/admin/api/account/reset-code', { account_id: currentAccountId });
      window.prompt('Reset code for ' + res.name + ' (shown once, valid 24 h):', res.code);
    } catch (e) {
      showMessage('Reset code failed: ' + e.message, true);
    }
  }

  async function revokeSessions() {
    if (!currentAccountId) return;
    if (!confirm('Are you sure you want to revoke all active sessions for this account?')) return;
    try {
      const res = await apiPost('/admin/api/sessions/revoke', { account_id: currentAccountId });
      showMessage(`Revoked ${res.revoked_count || 0} active session(s)`, false);
      openAccount(currentAccountId);
    } catch (e) {
      showMessage('Failed to revoke sessions: ' + e.message, true);
    }
  }

  function toggleBanForm(show) {
    const box = document.getElementById('banFormBox');
    if (!box) return;
    if (show === undefined) {
      box.style.display = box.style.display === 'none' ? 'block' : 'none';
    } else {
      box.style.display = show ? 'block' : 'none';
    }
  }

  function toggleResetRatingForm(show) {
    const box = document.getElementById('resetRatingBox');
    if (!box) return;
    if (show === undefined) {
      box.style.display = box.style.display === 'none' ? 'block' : 'none';
    } else {
      box.style.display = show ? 'block' : 'none';
    }
  }

  async function submitBan(accId) {
    const code = document.getElementById('banReasonCode').value;
    const len = document.getElementById('banLength').value;
    const text = document.getElementById('banReasonText').value.trim();
    try {
      await apiPost('/admin/api/ban', {
        account_id: accId,
        reason_code: code,
        length: len,
        reason_text: text
      });
      showMessage('Account banned successfully', false);
      openAccount(accId);
      loadFlags();
      loadPlayers();
    } catch (e) {
      showMessage('Error banning account: ' + e.message, true);
    }
  }

  async function banAccount(accId) {
    toggleBanForm(true);
  }

  async function unbanAccount(accId) {
    const reason = prompt('Enter reason for unban:');
    if (!reason || !reason.trim()) {
      if (reason !== null) showMessage('Unban cancelled: reason is required', true);
      return;
    }
    try {
      await apiPost('/admin/api/unban', { account_id: accId, reason: reason.trim() });
      showMessage('Account unbanned successfully', false);
      openAccount(accId);
      loadFlags();
      loadPlayers();
    } catch (e) {
      showMessage('Error unbanning account: ' + e.message, true);
    }
  }

  async function shadowBanAccount(accId, flag) {
    if (flag) {
      if (!confirm('Shadow ban this account? It will be marked flagged and only matched with flagged accounts.')) return;
      try {
        await apiPost('/admin/api/shadow-ban', { account_id: accId, reason: 'shadow ban' });
        showMessage('Account shadow banned (flagged)', false);
        openAccount(accId);
        loadPlayers();
      } catch (e) {
        showMessage('Error shadow banning account: ' + e.message, true);
      }
    } else {
      if (!confirm('Lift shadow ban? Account status will return to OK.')) return;
      try {
        await apiPost('/admin/api/unban', { account_id: accId, reason: 'lift shadow ban' });
        showMessage('Shadow ban lifted', false);
        openAccount(accId);
        loadPlayers();
      } catch (e) {
        showMessage('Error lifting shadow ban: ' + e.message, true);
      }
    }
  }

  async function renameAccount(accId) {
    if (!confirm('Reset player name to "Fighter #<player_no>"?')) return;
    try {
      const res = await apiPost('/admin/api/rename', { account_id: accId });
      showMessage(`Player renamed to ${res.name}`, false);
      openAccount(accId);
      loadPlayers();
    } catch (e) {
      showMessage('Error resetting name: ' + e.message, true);
    }
  }

  async function submitResetRating(accId) {
    const valInput = document.getElementById('resetRatingValue').value.trim();
    const reasonInput = document.getElementById('resetRatingReason').value.trim();
    if (!reasonInput) {
      showMessage('Error: reason is required to reset rating', true);
      return;
    }
    try {
      const res = await apiPost('/admin/api/rating/reset', {
        account_id: accId,
        rating: valInput ? parseFloat(valInput) : 1000.0,
        reason: reasonInput
      });
      showMessage(`Rating reset to ${res.rating}`, false);
      openAccount(accId);
      loadPlayers();
    } catch (e) {
      showMessage('Error resetting rating: ' + e.message, true);
    }
  }

  async function voidFight(fightId) {
    if (!confirm('Void fight #' + fightId + '? This will reverse rating changes.')) return;
    try {
      await apiPost('/admin/api/fight/void', { fight_id: fightId });
      showMessage('Fight #' + fightId + ' voided and ratings reversed', false);
      if (currentAccountId) openAccount(currentAccountId);
    } catch (e) {
      showMessage('Error voiding fight: ' + e.message, true);
    }
  }

  async function loadDashboard() {
    try {
      const data = await apiGet('/admin/api/dashboard');
      if (!data || !data.ok) return;

      // Online now
      document.getElementById('tileOnlineNow').textContent = data.online ? data.online.now : '-';
      document.getElementById('tileOnline15m').textContent = data.online ? data.online.last_15m : '-';
      document.getElementById('tileOnline24h').textContent = data.online ? data.online.last_24h : '-';

      // Profiles
      document.getElementById('tileProfilesTotal').textContent = data.profiles ? data.profiles.total : '-';
      document.getElementById('tileProfilesToday').textContent = data.profiles ? data.profiles.new_today : '-';
      document.getElementById('tileProfilesWeek').textContent = data.profiles ? data.profiles.new_this_week : '-';
      document.getElementById('tileProfilesV1').textContent = data.profiles ? data.profiles.v1_only : '-';
      document.getElementById('tileProfilesV2').textContent = data.profiles ? data.profiles.v2 : '-';

      // Fights
      document.getElementById('tileFightsToday').textContent = data.fights ? data.fights.today : '-';
      document.getElementById('tileFights7d').textContent = data.fights ? data.fights.last_7d : '-';
      const wr = data.fights && data.fights.attacker_win_rate !== undefined ? data.fights.attacker_win_rate + '%' : '-';
      document.getElementById('tileFightsWinRate').textContent = wr;

      // Flags
      const unrev = data.flags ? data.flags.unreviewed : 0;
      const flagsEl = document.getElementById('tileFlagsUnreviewed');
      flagsEl.textContent = unrev;
      flagsEl.style.color = unrev > 0 ? 'var(--warning)' : 'var(--primary)';
      document.getElementById('tileFlagsTotal').textContent = data.flags ? data.flags.total : '-';

      // Bans
      const bansEl = document.getElementById('tileBansActive');
      bansEl.textContent = data.bans ? data.bans.active : '-';
      document.getElementById('tileBansEnding24h').textContent = data.bans ? data.bans.temp_ending_24h : '0';

      // Health
      document.getElementById('tileHealthUptime').textContent = data.health ? data.health.uptime : '-';
      document.getElementById('tileHealthVersion').textContent = data.health ? 'v' + data.health.version : '-';
      const formatBytes = (b) => {
        if (!b) return '0 B';
        if (b < 1024) return b + ' B';
        if (b < 1048576) return (b / 1024).toFixed(1) + ' KB';
        return (b / 1048576).toFixed(1) + ' MB';
      };
      document.getElementById('tileHealthDb').textContent = data.health ? formatBytes(data.health.db_size) : '-';
      document.getElementById('tileHealthWal').textContent = data.health ? formatBytes(data.health.wal_size) : '-';
      document.getElementById('tileHealthBackup').textContent = data.health ? (data.health.last_backup_time || 'None') : 'None';
      const elReqs = document.getElementById('tileHealthReqs');
      if (elReqs) elReqs.textContent = data.health ? (data.health.requests_60m || 0) : '0';
      const elRpm = document.getElementById('tileHealthRpm');
      if (elRpm) elRpm.textContent = data.health ? (data.health.requests_per_min || 0) : '0';
      const el4xx = document.getElementById('tileHealth4xx');
      if (el4xx) el4xx.textContent = data.health ? (data.health.errors_4xx_60m || 0) : '0';
      const el5xx = document.getElementById('tileHealth5xx');
      if (el5xx) el5xx.textContent = data.health ? (data.health.errors_5xx_60m || 0) : '0';

      // Charts
      if (data.charts_svg) {
        if (data.charts_svg.active_players) {
          document.getElementById('chartActiveSvg').innerHTML = data.charts_svg.active_players;
        }
        if (data.charts_svg.fights) {
          document.getElementById('chartFightsSvg').innerHTML = data.charts_svg.fights;
        }
      }
    } catch (e) {
      console.error('Failed to load dashboard:', e);
    }
  }

  let activeTab = 'dashboard';
  function switchTab(tab) {
    activeTab = tab;
    document.getElementById('viewDashboard').style.display = tab === 'dashboard' ? 'block' : 'none';
    document.getElementById('viewOps').style.display = tab === 'ops' ? 'block' : 'none';
    document.getElementById('viewLogs').style.display = tab === 'logs' ? 'block' : 'none';
    document.getElementById('viewSeasons').style.display = tab === 'seasons' ? 'block' : 'none';
    document.getElementById('viewCups').style.display = tab === 'cups' ? 'block' : 'none';
    document.getElementById('viewVs').style.display = tab === 'vs' ? 'block' : 'none';
    document.getElementById('viewSaves').style.display = tab === 'saves' ? 'block' : 'none';

    document.getElementById('tabBtnDashboard').className = 'tab-btn' + (tab === 'dashboard' ? ' active' : '');
    document.getElementById('tabBtnOps').className = 'tab-btn' + (tab === 'ops' ? ' active' : '');
    document.getElementById('tabBtnLogs').className = 'tab-btn' + (tab === 'logs' ? ' active' : '');
    document.getElementById('tabBtnSeasons').className = 'tab-btn' + (tab === 'seasons' ? ' active' : '');
    document.getElementById('tabBtnCups').className = 'tab-btn' + (tab === 'cups' ? ' active' : '');
    document.getElementById('tabBtnVs').className = 'tab-btn' + (tab === 'vs' ? ' active' : '');
    document.getElementById('tabBtnSaves').className = 'tab-btn' + (tab === 'saves' ? ' active' : '');

    if (tab === 'ops') {
      loadOperations();
    } else if (tab === 'logs') {
      loadLogs();
    } else if (tab === 'seasons') {
      loadSeasons();
    } else if (tab === 'cups') {
      loadCups();
    } else if (tab === 'saves') {
      loadSavesList();
    } else if (tab === 'vs') {
      loadVsMatches();
    }
  }

  async function loadVsMatches() {
    try {
      const data = await apiGet('/admin/api/vs/matches');
      const tbody = document.getElementById('vsMatchesBody');
      if (!data.matches || data.matches.length === 0) {
        tbody.innerHTML = '<tr><td colspan="8" style="text-align: center; color: var(--text-muted); padding: 16px;">No VS matches found</td></tr>';
        return;
      }
      tbody.innerHTML = data.matches.map(m => {
        const players = esc(m.host_name || ('#' + m.host_no)) + ' vs ' + esc(m.guest_name || ('#' + m.guest_no));
        const winner = m.winner ? esc('#' + m.winner) : '-';
        let rc = '-';
        if (m.host_rating_change !== null || m.guest_rating_change !== null) {
          const h = m.host_rating_change !== null ? (m.host_rating_change >= 0 ? '+' : '') + m.host_rating_change.toFixed(1) : '-';
          const g = m.guest_rating_change !== null ? (m.guest_rating_change >= 0 ? '+' : '') + m.guest_rating_change.toFixed(1) : '-';
          rc = 'H: ' + h + ' / G: ' + g;
        }
        let framesStr = '-';
        if (m.host_frames !== null && m.host_frames !== undefined && m.guest_frames !== null && m.guest_frames !== undefined) {
          framesStr = esc(m.host_frames) + ' / ' + esc(m.guest_frames);
        }
        let statusBadge = `<span class="badge ${m.status === 'rated' ? 'badge-ok' : (m.status === 'disputed' ? 'badge-error' : '')}">${esc(m.status)}</span>`;
        if (m.quit) {
          statusBadge += ' <span class="badge badge-error" style="background: #dc2626; color: #fff;">QUIT</span>';
        }
        const dispute = m.dispute_flag ? '<span class="badge badge-warning">DISPUTE</span>' : '<span class="badge">No</span>';
        let acts = '-';
        if (m.status === 'disputed') {
          acts = `<button class="btn-secondary btn-sm" onclick="adminVsAction(${m.id}, 'no_contest')">No Contest</button> ` +
                 `<button class="btn-primary btn-sm" onclick="adminVsAction(${m.id}, 'award', 'host')">Award Host</button> ` +
                 `<button class="btn-primary btn-sm" onclick="adminVsAction(${m.id}, 'award', 'guest')">Award Guest</button>`;
        }
        return `<tr>
          <td>#${m.id}</td>
          <td>${players}</td>
          <td>${statusBadge}</td>
          <td>${framesStr}</td>
          <td>${winner}</td>
          <td>${esc(rc)}</td>
          <td>${dispute}</td>
          <td>${acts}</td>
        </tr>`;
      }).join('');
    } catch (e) {
      showMessage('Error loading VS matches: ' + e.message, true);
    }
  }

  async function adminVsAction(mid, action, side) {
    if (!confirm(`Are you sure you want to mark match #${mid} as ${action}${side ? ' (' + side + ')' : ''}?`)) return;
    try {
      const res = await apiPost('/admin/api/vs/action', { match_id: mid, action: action, side: side });
      showMessage(`Match #${mid} updated: ${res.status}`, false);
      loadVsMatches();
    } catch (e) {
      showMessage('Error: ' + e.message, true);
    }
  }

  async function loadCups() {
    try {
      const data = await apiGet('/admin/api/cups');
      const act = data.active_cup;
      const elInfo = document.getElementById('activeCupInfo');
      const elActions = document.getElementById('activeCupActions');
      if (act) {
        elInfo.innerHTML = `<strong>${esc(act.name)}</strong> (ID: <code>${esc(act.id)}</code>) &middot; Status: <span class="badge badge-ok">${esc(act.status)}</span><br>` +
          `<small style="color: var(--text-muted);">Window: ${esc(act.starts_str)} to ${esc(act.ends_str)} &middot; ` +
          `Entrants: ${esc(act.size || 0)}</small>`;
        let actsHtml = '';
        if (act.status.startsWith('round_')) {
          actsHtml += `<button class="btn-warning btn-sm" onclick="advanceCupRound('${esc(act.id)}')">Force-Advance Round</button>`;
        }
        actsHtml += `<button class="btn-danger btn-sm" onclick="cancelCup('${esc(act.id)}')">Cancel Cup</button>`;
        actsHtml += `<a href="/cup/${encodeURIComponent(act.id)}" target="_blank" class="btn-primary btn-sm" style="text-decoration:none;">View Bracket</a>`;
        elActions.innerHTML = actsHtml;
      } else {
        elInfo.innerHTML = '<em>No active tournament. Create one below or wait for scheduled draw.</em>';
        elActions.innerHTML = '';
      }

      const tpls = data.templates || [];
      const sel = document.getElementById('cupTemplateSelect');
      sel.innerHTML = tpls.map(t => `<option value="${t.id}">${esc(t.name)} (ID ${t.id}, ${t.kind})</option>`).join('');

      const cups = data.cups || [];
      const tbody = document.getElementById('cupsTableBody');
      if (cups.length === 0) {
        tbody.innerHTML = '<tr><td colspan="7" style="text-align: center; color: var(--text-muted); padding: 16px;">No tournaments found.</td></tr>';
      } else {
        tbody.innerHTML = cups.map(c => `
          <tr>
            <td><code>${esc(c.id)}</code></td>
            <td><strong>${esc(c.name)}</strong></td>
            <td><span class="badge badge-reviewed">${esc(c.status)}</span></td>
            <td><small>${esc(c.starts_str)}</small></td>
            <td><small>${esc(c.ends_str)}</small></td>
            <td>${esc(c.size || 0)}</td>
            <td>
              <a href="/cup/${encodeURIComponent(c.id)}" target="_blank" class="link-btn">Bracket</a>
              ${c.status.startsWith('round_') ? ` &middot; <button class="link-btn" style="color: var(--warning);" onclick="advanceCupRound('${esc(c.id)}')">Advance</button>` : ''}
              ${c.status !== 'finished' && c.status !== 'cancelled' ? ` &middot; <button class="link-btn" style="color: var(--danger-btn);" onclick="cancelCup('${esc(c.id)}')">Cancel</button>` : ''}
            </td>
          </tr>
        `).join('');
      }
    } catch (e) {
      showMessage('Error loading cups: ' + e.message, true);
    }
  }

  async function createCupFromTemplate() {
    const sel = document.getElementById('cupTemplateSelect');
    const tid = parseInt(sel.value);
    if (!tid) return;
    try {
      const res = await apiPost('/admin/api/cup/create', { template_id: tid });
      showMessage('Tournament ' + res.cup_id + ' created', false);
      loadCups();
    } catch (e) {
      showMessage('Error creating cup: ' + e.message, true);
    }
  }

  async function cancelCup(cupId) {
    if (!confirm('Are you sure you want to cancel tournament ' + cupId + '?')) return;
    try {
      await apiPost('/admin/api/cup/cancel', { cup_id: cupId });
      showMessage('Tournament ' + cupId + ' cancelled', false);
      loadCups();
    } catch (e) {
      showMessage('Error cancelling cup: ' + e.message, true);
    }
  }

  async function advanceCupRound(cupId) {
    if (!confirm('Force-advance current round for ' + cupId + '? Unfinished matches will be decided by no-show.')) return;
    try {
      const res = await apiPost('/admin/api/cup/advance', { cup_id: cupId });
      showMessage('Tournament ' + cupId + ' advanced: ' + res.new_status, false);
      loadCups();
    } catch (e) {
      showMessage('Error advancing cup: ' + e.message, true);
    }
  }

  async function loadSeasons() {
    try {
      const data = await apiGet('/admin/api/seasons');
      const cur = data.current_season || {};
      const elCur = document.getElementById('seasonCurrentInfo');
      if (cur.active) {
        elCur.innerHTML = `<strong>${esc(cur.name)}</strong> (ID: ${esc(cur.season_id)}) &middot; State: <span class="badge badge-ok">${esc(cur.state)}</span><br>` +
          `<small style="color: var(--text-muted);">Window: ${esc(cur.starts_str)} to ${esc(cur.ends_str)} &middot; ` +
          `Active fighters: ${cur.total_participants} &middot; Qualified: ${cur.qualified_count}</small>`;
      } else {
        elCur.innerHTML = `<em>${esc(cur.message || 'No active season')}</em>`;
      }

      const top10 = data.top10 || [];
      const tbody = document.getElementById('seasonsTop10Body');
      if (top10.length === 0) {
        tbody.innerHTML = '<tr><td colspan="10" style="text-align: center; color: var(--text-muted); padding: 16px;">No qualified fighters yet in active season</td></tr>';
      } else {
        let html = '';
        for (const p of top10) {
          const heldBadge = p.held ? '<span class="badge badge-banned">HELD</span>' : '<span class="badge badge-ok">OK</span>';
          html += `<tr>
            <td style="padding: 8px 12px;"><strong>#${p.rank}</strong></td>
            <td style="padding: 8px 12px;">#${p.player_no}</td>
            <td style="padding: 8px 12px;"><strong>${esc(p.name)}</strong></td>
            <td style="padding: 8px 12px;">${Math.round(p.rating)}</td>
            <td style="padding: 8px 12px;">${p.attacks}</td>
            <td style="padding: 8px 12px;">${p.distinct_opps}</td>
            <td style="padding: 8px 12px;">${p.wins}</td>
            <td style="padding: 8px 12px;">${p.flags > 0 ? ('<span class="badge badge-warn">' + p.flags + ' flags</span>') : '0'}</td>
            <td style="padding: 8px 12px;">${heldBadge}</td>
            <td style="padding: 8px 12px;">
              <button class="btn-sm ${p.held ? 'btn-success' : 'btn-danger'}" onclick="toggleSeasonHold(${p.player_no})">${p.held ? 'Release' : 'Hold'}</button>
            </td>
          </tr>`;
        }
        tbody.innerHTML = html;
      }

      const past = data.past_seasons || [];
      const pastBody = document.getElementById('seasonsPastBody');
      if (past.length === 0) {
        pastBody.innerHTML = '<tr><td colspan="3" style="text-align: center; color: var(--text-muted); padding: 16px;">No closed seasons yet</td></tr>';
      } else {
        let html = '';
        for (const s of past) {
          html += `<tr>
            <td style="padding: 8px 12px;">Season ${s.id}</td>
            <td style="padding: 8px 12px;"><strong>${esc(s.name)}</strong></td>
            <td style="padding: 8px 12px;">
              <button class="btn-sm btn-primary" onclick="regrantSeason(${s.id})">Regrant Badges</button>
            </td>
          </tr>`;
        }
        pastBody.innerHTML = html;
      }
    } catch (e) {
      console.error('Failed to load seasons:', e);
    }
  }

  async function closeSeasonNow() {
    if (!confirm('Close active season immediately and open next season?')) return;
    try {
      await apiPost('/admin/api/season/close', {});
      showMessage('Season closed successfully!', false);
      loadSeasons();
    } catch (e) {
      showMessage('Failed to close season: ' + e.message, true);
    }
  }

  async function toggleSeasonHold(playerNo) {
    try {
      const res = await apiPost('/admin/api/season/hold', { player_no: playerNo });
      showMessage('Hold ' + (res.held ? 'placed on' : 'released for') + ' #' + playerNo, false);
      loadSeasons();
    } catch (e) {
      showMessage('Failed to update hold: ' + e.message, true);
    }
  }

  async function regrantSeason(seasonId) {
    if (!confirm('Regrant badges for Season ' + seasonId + '?')) return;
    try {
      const res = await apiPost('/admin/api/season/regrant', { season_id: seasonId });
      showMessage('Season ' + seasonId + ' rewards regranted (' + res.granted_count + ' badges granted)', false);
      loadSeasons();
    } catch (e) {
      showMessage('Failed to regrant rewards: ' + e.message, true);
    }
  }

  async function loadLogs() {
    try {
      const lvl = document.getElementById('logLevelSelect').value;
      const url = '/admin/api/logs' + (lvl ? ('?level=' + encodeURIComponent(lvl)) : '');
      const data = await apiGet(url);
      const tbody = document.getElementById('logsTableBody');
      const list = data.logs || [];
      if (list.length === 0) {
        tbody.innerHTML = '<tr><td colspan="3" style="text-align: center; color: var(--text-muted);">No log entries found</td></tr>';
        return;
      }
      let html = '';
      for (const log of list) {
        const timeStr = log.at ? new Date(log.at * 1000).toLocaleTimeString() : '-';
        const lvl = (log.level || 'info').toLowerCase();
        let badgeClass = 'badge-info';
        if (lvl === 'warn') badgeClass = 'badge-warn';
        else if (lvl === 'error') badgeClass = 'badge-error';
        html += `<tr>
          <td><small style="color: var(--text-muted);">${esc(timeStr)}</small></td>
          <td><span class="badge ${badgeClass}">${esc(lvl.toUpperCase())}</span></td>
          <td class="log-line">${esc(log.message)}</td>
        </tr>`;
      }
      tbody.innerHTML = html;
    } catch (e) {
      console.error('Failed to load logs:', e);
    }
  }

  async function loadBackups() {
    try {
      const data = await apiGet('/admin/api/backups');
      const tbody = document.getElementById('backupsTableBody');
      const list = data.backups || [];
      if (list.length === 0) {
        tbody.innerHTML = '<tr><td colspan="3" style="text-align: center; color: var(--text-muted);">No backups found</td></tr>';
        return;
      }
      const formatBytes = (b) => {
        if (!b) return '0 B';
        if (b < 1024) return b + ' B';
        if (b < 1048576) return (b / 1024).toFixed(1) + ' KB';
        return (b / 1048576).toFixed(1) + ' MB';
      };
      let html = '';
      for (const b of list) {
        html += `<tr>
          <td><code>${esc(b.filename)}</code></td>
          <td><small>${esc(b.time || '-')}</small></td>
          <td>${esc(formatBytes(b.size))}</td>
        </tr>`;
      }
      tbody.innerHTML = html;
    } catch (e) {
      console.error('Failed to load backups:', e);
    }
  }

  async function loadSettings() {
    try {
      const data = await apiGet('/admin/api/settings');
      if (data && data.limits) {
        for (const [k, v] of Object.entries(data.limits)) {
          const el = document.getElementById('lim_' + k);
          if (el) el.textContent = String(v);
        }
      }
    } catch (e) {
      console.error('Failed to load settings:', e);
    }
  }

  let patchBaseTables = [];

  function updateDownloadCurrentLinks() {
    const sel = document.getElementById('patchTablePicker');
    const tbl = sel ? sel.value : '';
    const baseLink = document.getElementById('patchDownloadBaseLink');
    const activeLink = document.getElementById('patchDownloadActiveLink');
    if (!tbl) {
      if (baseLink) baseLink.href = '#';
      if (activeLink) activeLink.href = '#';
      return;
    }
    const enc = encodeURIComponent(tbl);
    if (baseLink) baseLink.href = '/admin/api/patch/table?name=' + enc + '&source=base';
    if (activeLink) activeLink.href = '/admin/api/patch/table?name=' + enc + '&source=active';
  }

  async function loadPatches() {
    const tbody = document.getElementById('patchesTableBody');
    if (!tbody) return;
    try {
      const data = await apiGet('/admin/api/patches');
      if (!data || !data.ok) {
        tbody.innerHTML = '<tr><td colspan="7" style="text-align: center; color: var(--danger);">Failed to load patches: ' + esc((data && data.error) || 'unknown error') + '</td></tr>';
        return;
      }
      if (data.base_tables && Array.isArray(data.base_tables)) {
        patchBaseTables = data.base_tables;
        const sel = document.getElementById('patchTablePicker');
        if (sel) {
          const curVal = sel.value;
          let optHtml = '<option value="">-- Choose table --</option>';
          optHtml += '<option value="catalog.json">catalog.json</option>';
          for (const t of patchBaseTables) {
            const fn = t + '.json';
            optHtml += '<option value="' + esc(fn) + '">' + esc(fn) + '</option>';
          }
          sel.innerHTML = optHtml;
          sel.value = curVal;
          updateDownloadCurrentLinks();
        }
      }
      const versions = data.versions || [];
      if (versions.length === 0) {
        tbody.innerHTML = '<tr><td colspan="7" style="text-align: center; color: var(--text-muted); padding: 16px;">No patch versions created yet.</td></tr>';
        return;
      }
      let html = '';
      for (const v of versions) {
        const fileNames = (v.files || []).map(f => f.name).join(', ') || 'none';
        const fileCount = (v.files || []).length;
        const statusBadge = v.status === 'active'
          ? '<span class="badge badge-ok">ACTIVE</span>'
          : '<span class="badge badge-muted">OLD</span>';
        const actBtn = v.status === 'active'
          ? ''
          : '<button class="btn-primary btn-sm" onclick="activatePatchVersion(' + v.id + ')">Activate</button>';
        const timeStr = v.created_at ? new Date(v.created_at * 1000).toLocaleString() : '-';
        html += '<tr>' +
          '<td>#' + esc(String(v.id)) + '</td>' +
          '<td style="font-size: 0.8rem;">' + esc(timeStr) + '</td>' +
          '<td>' + esc(v.note || '') + '</td>' +
          '<td style="font-size: 0.8rem;" title="' + esc(fileNames) + '">' +
            '<strong>' + fileCount + ' files</strong>: ' + esc(fileNames.length > 40 ? fileNames.substring(0, 37) + '...' : fileNames) +
          '</td>' +
          '<td>' + esc(String(v.min_build)) + '</td>' +
          '<td>' + statusBadge + '</td>' +
          '<td>' + actBtn + '</td>' +
        '</tr>';
      }
      tbody.innerHTML = html;
    } catch (e) {
      console.error('Failed to load patches:', e);
      tbody.innerHTML = '<tr><td colspan="7" style="text-align: center; color: var(--danger);">Error loading patches: ' + esc(String(e)) + '</td></tr>';
    }
  }

  async function activatePatchVersion(vid) {
    try {
      const res = await apiPost('/admin/api/patch/activate', { version_id: vid });
      if (res && res.ok) {
        showMessage('Patch version #' + vid + ' activated', false);
        loadPatches();
      } else {
        showMessage('Failed to activate version: ' + ((res && res.error) || 'unknown error'), true);
      }
    } catch (e) {
      showMessage('Error activating version: ' + String(e), true);
    }
  }

  async function disableAllPatches() {
    if (!confirm('Are you sure you want to disable all patches? Players will fall back to APK data.')) {
      return;
    }
    try {
      const res = await apiPost('/admin/api/patch/disable', {});
      if (res && res.ok) {
        showMessage('All data patches disabled', false);
        loadPatches();
      } else {
        showMessage('Failed to disable patches: ' + ((res && res.error) || 'unknown error'), true);
      }
    } catch (e) {
      showMessage('Error disabling patches: ' + String(e), true);
    }
  }

  async function submitPatchPublish() {
    const sel = document.getElementById('patchTablePicker');
    const tableName = sel ? sel.value : '';
    if (!tableName) {
      alert('Please select a table to patch.');
      return;
    }
    const fileInput = document.getElementById('patchFileInput');
    if (!fileInput || !fileInput.files || fileInput.files.length === 0) {
      alert('Please select a JSON file to upload.');
      return;
    }
    const file = fileInput.files[0];
    const note = (document.getElementById('patchNoteInput').value || '').trim();
    const minBuild = parseInt(document.getElementById('patchMinBuildInput').value || '2', 10);

    const warnContainer = document.getElementById('patchWarningsContainer');
    const warnList = document.getElementById('patchWarningsList');
    if (warnContainer) warnContainer.style.display = 'none';
    if (warnList) warnList.innerHTML = '';

    const reader = new FileReader();
    reader.onload = async function(evt) {
      const content = evt.target.result;
      try {
        const payload = {
          note: note,
          min_build: minBuild,
          files: [{ name: tableName, content: content }]
        };
        const res = await apiPost('/admin/api/patch/publish', payload);
        if (res && res.ok) {
          showMessage('Published patch version #' + res.version, false);
          if (fileInput) fileInput.value = '';
          if (res.warnings && res.warnings.length > 0) {
            if (warnContainer && warnList) {
              warnContainer.style.display = 'block';
              warnList.innerHTML = res.warnings.map(w => '<li>' + esc(w) + '</li>').join('');
            }
          }
          loadPatches();
        } else {
          alert('Publish failed: ' + ((res && res.error) || 'unknown error'));
        }
      } catch (e) {
        alert('Error publishing patch: ' + String(e));
      }
    };
    reader.onerror = function() {
      alert('Failed to read selected file');
    };
    reader.readAsText(file);
  }

  let currentMaintenanceState = false;
  async function loadOperations() {
    try {
      const sett = await apiGet('/admin/api/settings');
      currentMaintenanceState = Boolean(sett.maintenance);
      const badge = document.getElementById('maintStatusBadge');
      badge.textContent = currentMaintenanceState ? 'ACTIVE (503)' : 'OFF';
      badge.className = 'badge ' + (currentMaintenanceState ? 'badge-banned' : 'badge-ok');

      const btn = document.getElementById('maintToggleBtn');
      btn.textContent = currentMaintenanceState ? 'Disable Maintenance Mode' : 'Enable Maintenance Mode';
      btn.className = currentMaintenanceState ? 'btn-success' : 'btn-warning';

      document.getElementById('motdInput').value = sett.motd || '';
      loadBackups();
      loadSettings();
      loadClientUpdate();
      loadMessages();
      loadPatches();
    } catch (e) {
      console.error('Failed to load operations:', e);
    }
  }

  let currentMinBuild = 0;
  let adminMessagesList = [];

  async function loadClientUpdate() {
    try {
      const res = await apiGet('/admin/api/client-update');
      document.getElementById('clientLatestBuild').value = res.client_latest_build ?? 0;
      document.getElementById('clientMinBuild').value = res.client_min_build ?? 0;
      document.getElementById('clientUpdateUrl').value = res.client_update_url || '';
      document.getElementById('clientUpdateText').value = res.client_update_text || '';
      currentMinBuild = parseInt(res.client_min_build, 10) || 0;
    } catch (e) {
      console.error('Failed to load client update settings:', e);
    }
  }

  async function saveClientUpdate() {
    const latest = parseInt(document.getElementById('clientLatestBuild').value, 10) || 0;
    const min = parseInt(document.getElementById('clientMinBuild').value, 10) || 0;
    const url = document.getElementById('clientUpdateUrl').value.trim();
    const text = document.getElementById('clientUpdateText').value.trim();

    if (min > latest) {
      showMessage('Minimum build cannot be greater than latest build', true);
      return;
    }
    if (min > currentMinBuild) {
      if (!confirm('Raising the minimum build to ' + min + ' will block players below build ' + min + ' from online play (/v2/fight/start, /v2/fight/end, /v2/vs/result, VS socket). Are you sure?')) {
        return;
      }
    }
    try {
      await apiPost('/admin/api/client-update', {
        client_latest_build: latest,
        client_min_build: min,
        client_update_url: url,
        client_update_text: text
      });
      currentMinBuild = min;
      showMessage('Client update settings saved', false);
      loadClientUpdate();
    } catch (e) {
      showMessage(e.message, true);
    }
  }

  function formatUnixSec(s) {
    if (!s) return '';
    try {
      const d = new Date(s * 1000);
      return d.toLocaleDateString() + ' ' + d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
    } catch (e) {
      return String(s);
    }
  }

  async function loadMessages() {
    try {
      const res = await apiGet('/admin/api/messages');
      adminMessagesList = res.messages || [];
      const tbody = document.getElementById('messagesTableBody');
      if (!adminMessagesList.length) {
        tbody.innerHTML = '<tr><td colspan="7" style="text-align: center; color: var(--text-muted); padding: 16px;">No messages created yet</td></tr>';
        return;
      }
      tbody.innerHTML = adminMessagesList.map(function(m) {
        let statusBadge = '';
        if (m.status === 'live') {
          statusBadge = '<span class="badge badge-ok">LIVE</span>';
        } else if (m.status === 'scheduled') {
          statusBadge = '<span class="badge" style="background: #2563eb; color: #fff;">SCHEDULED</span>';
        } else if (m.status === 'ended') {
          statusBadge = '<span class="badge" style="background: #4b5563; color: #d1d5db;">ENDED</span>';
        } else {
          statusBadge = '<span class="badge badge-banned">OFF</span>';
        }

        let buildsStr = 'All';
        if (m.min_build != null && m.max_build != null) {
          buildsStr = esc(m.min_build) + '..' + esc(m.max_build);
        } else if (m.min_build != null) {
          buildsStr = '&ge; ' + esc(m.min_build);
        } else if (m.max_build != null) {
          buildsStr = '&le; ' + esc(m.max_build);
        }

        let schedStr = 'Always';
        if (m.starts_at || m.ends_at) {
          const sStr = m.starts_at ? formatUnixSec(m.starts_at) : 'Now';
          const eStr = m.ends_at ? formatUnixSec(m.ends_at) : '&infin;';
          schedStr = sStr + ' &rarr; ' + eStr;
        }

        const kindBadge = m.kind === 'update'
          ? '<span class="badge" style="background: #7c3aed; color: #fff;">UPDATE</span>'
          : '<span class="badge badge-ok">NEWS</span>';

        return '<tr>' +
          '<td>' + esc(m.id) + '</td>' +
          '<td>' + kindBadge + '</td>' +
          '<td><strong>' + esc(m.title) + '</strong></td>' +
          '<td>' + statusBadge + '</td>' +
          '<td>' + buildsStr + '</td>' +
          '<td style="font-size: 0.8rem; color: var(--text-muted);">' + schedStr + '</td>' +
          '<td>' +
            '<div style="display: flex; gap: 4px;">' +
              '<button class="btn-primary btn-sm" onclick="editMessage(' + m.id + ')">Edit</button>' +
              (m.active ? '<button class="btn-warning btn-sm" onclick="endMessage(' + m.id + ')">End now</button>' : '') +
              '<button class="btn-danger btn-sm" onclick="deleteMessage(' + m.id + ')">Delete</button>' +
            '</div>' +
          '</td>' +
        '</tr>';
      }).join('');
    } catch (e) {
      console.error('Failed to load messages:', e);
    }
  }

  function updateMessagePreview() {
    const kind = document.getElementById('msgKind').value;
    const title = document.getElementById('msgTitle').value.trim() || 'Announcement Title';
    const body = document.getElementById('msgBody').value || 'Message preview body will appear here...';
    const linkUrl = document.getElementById('msgLinkUrl').value.trim();
    const linkLabel = document.getElementById('msgLinkLabel').value.trim() || 'Open link';

    const pKind = document.getElementById('previewKind');
    pKind.textContent = kind.toUpperCase();
    pKind.className = 'badge ' + (kind === 'update' ? 'badge-primary' : 'badge-ok');
    if (kind === 'update') {
      pKind.style.background = '#7c3aed';
      pKind.style.color = '#fff';
    } else {
      pKind.style.background = '';
      pKind.style.color = '';
    }

    document.getElementById('previewTitle').textContent = title;
    document.getElementById('previewBody').textContent = body;

    const linkContainer = document.getElementById('previewLinkContainer');
    if (linkUrl) {
      linkContainer.style.display = 'block';
      document.getElementById('previewLinkLabel').textContent = linkLabel;
    } else {
      linkContainer.style.display = 'none';
    }
  }

  // datetime-local inputs use the admin's local time; the server stores unix seconds.
  function unixToLocalInput(sec) {
    if (sec == null || sec === '') return '';
    const d = new Date(sec * 1000);
    const pad = function(n) { return String(n).padStart(2, '0'); };
    return d.getFullYear() + '-' + pad(d.getMonth() + 1) + '-' + pad(d.getDate()) + 'T' + pad(d.getHours()) + ':' + pad(d.getMinutes());
  }

  function localInputToUnix(str) {
    if (!str) return null;
    const ms = new Date(str).getTime();
    return isNaN(ms) ? null : Math.floor(ms / 1000);
  }

  function resetMessageForm() {
    document.getElementById('msgId').value = '';
    document.getElementById('msgKind').value = 'news';
    document.getElementById('msgTitle').value = '';
    document.getElementById('msgBody').value = '';
    document.getElementById('msgLinkUrl').value = '';
    document.getElementById('msgLinkLabel').value = 'Open link';
    document.getElementById('msgMinBuild').value = '';
    document.getElementById('msgMaxBuild').value = '';
    document.getElementById('msgStartsAt').value = '';
    document.getElementById('msgEndsAt').value = '';
    document.getElementById('msgActive').checked = true;
    document.getElementById('msgFormHeading').textContent = 'New Message';
    document.getElementById('msgSaveBtn').textContent = 'Create Message';
    updateMessagePreview();
  }

  function editMessage(id) {
    const m = adminMessagesList.find(function(x) { return x.id === id; });
    if (!m) return;
    document.getElementById('msgId').value = m.id;
    document.getElementById('msgKind').value = m.kind || 'news';
    document.getElementById('msgTitle').value = m.title || '';
    document.getElementById('msgBody').value = m.body || '';
    document.getElementById('msgLinkUrl').value = m.link_url || '';
    document.getElementById('msgLinkLabel').value = m.link_label || 'Open link';
    document.getElementById('msgMinBuild').value = m.min_build != null ? m.min_build : '';
    document.getElementById('msgMaxBuild').value = m.max_build != null ? m.max_build : '';
    document.getElementById('msgStartsAt').value = unixToLocalInput(m.starts_at);
    document.getElementById('msgEndsAt').value = unixToLocalInput(m.ends_at);
    document.getElementById('msgActive').checked = !!m.active;
    document.getElementById('msgFormHeading').textContent = 'Edit Message #' + m.id;
    document.getElementById('msgSaveBtn').textContent = 'Save Changes';
    updateMessagePreview();
    document.getElementById('msgFormHeading').scrollIntoView({ behavior: 'smooth' });
  }

  async function saveMessage() {
    const idStr = document.getElementById('msgId').value;
    const kind = document.getElementById('msgKind').value;
    const title = document.getElementById('msgTitle').value.trim();
    const body = document.getElementById('msgBody').value;
    const linkUrl = document.getElementById('msgLinkUrl').value.trim();
    const linkLabel = document.getElementById('msgLinkLabel').value.trim();
    const minBuildStr = document.getElementById('msgMinBuild').value;
    const maxBuildStr = document.getElementById('msgMaxBuild').value;
    const startsAtStr = document.getElementById('msgStartsAt').value;
    const endsAtStr = document.getElementById('msgEndsAt').value;
    const active = document.getElementById('msgActive').checked ? 1 : 0;

    const payload = {
      kind: kind,
      title: title,
      body: body,
      link_url: linkUrl || null,
      link_label: linkLabel || 'Open link',
      min_build: minBuildStr !== '' ? parseInt(minBuildStr, 10) : null,
      max_build: maxBuildStr !== '' ? parseInt(maxBuildStr, 10) : null,
      starts_at: localInputToUnix(startsAtStr),
      ends_at: localInputToUnix(endsAtStr),
      active: active
    };

    try {
      if (idStr) {
        payload.id = parseInt(idStr, 10);
        await apiPost('/admin/api/message/update', payload);
        showMessage('Message #' + payload.id + ' updated', false);
      } else {
        const res = await apiPost('/admin/api/message/create', payload);
        showMessage('Message #' + res.id + ' created', false);
      }
      resetMessageForm();
      loadMessages();
    } catch (e) {
      showMessage(e.message, true);
    }
  }

  async function endMessage(id) {
    if (!confirm('End message #' + id + ' now? Active will be set to 0.')) return;
    try {
      await apiPost('/admin/api/message/end', { id: id });
      showMessage('Message #' + id + ' ended', false);
      loadMessages();
    } catch (e) {
      showMessage(e.message, true);
    }
  }

  async function deleteMessage(id) {
    if (!confirm('Permanently delete message #' + id + '?')) return;
    try {
      await apiPost('/admin/api/message/delete', { id: id });
      showMessage('Message #' + id + ' deleted', false);
      if (document.getElementById('msgId').value == id) {
        resetMessageForm();
      }
      loadMessages();
    } catch (e) {
      showMessage(e.message, true);
    }
  }

  async function toggleMaintenance() {
    const newState = !currentMaintenanceState;
    if (!confirm(newState ? 'Enable maintenance mode? /v2/fight/start and /v1/opponents will return 503.' : 'Disable maintenance mode? Normal fight creation will resume.')) {
      return;
    }
    try {
      const res = await apiPost('/admin/api/maintenance', { enabled: newState });
      showMessage('Maintenance mode ' + (res.maintenance ? 'enabled' : 'disabled'), false);
      loadOperations();
    } catch (e) {
      showMessage(e.message, true);
    }
  }

  async function saveMotd() {
    const text = document.getElementById('motdInput').value.trim();
    try {
      await apiPost('/admin/api/motd', { motd: text });
      showMessage('Server announcement saved', false);
      loadOperations();
    } catch (e) {
      showMessage(e.message, true);
    }
  }

  async function clearMotd() {
    try {
      await apiPost('/admin/api/motd', { motd: '' });
      document.getElementById('motdInput').value = '';
      showMessage('Server announcement cleared', false);
      loadOperations();
    } catch (e) {
      showMessage(e.message, true);
    }
  }

  async function triggerBackup() {
    try {
      const res = await apiPost('/admin/api/backup', {});
      showMessage('Backup created: ' + res.filename, false);
      loadBackups();
      loadDashboard();
    } catch (e) {
      showMessage(e.message, true);
    }
  }

  // Load dashboard, flags, players, suspicious pairs, and bursts on page load
  loadDashboard();
  loadFlags();
  loadPlayers(1);
  loadSuspiciousPairs();
  loadBursts();

  async function openFightDetailModal(fightId) {
    try {
      const data = await apiGet('/admin/api/fight?id=' + fightId);
      if (!data || !data.ok) return;
      const f = data.fight;
      const rEvents = data.rating_events || [];
      let rEventsHtml = '';
      for (const re of rEvents) {
        const sign = re.delta > 0 ? '+' : '';
        rEventsHtml += `<div>Player <code>${esc(re.player)}</code>: ${sign}${re.delta} (${re.before} &rarr; ${re.after}) [${(re.reason_codes || []).map(esc).join(', ')}]</div>`;
      }
      const rounds = data.rounds || [];
      let roundsHtml = '';
      if (rounds.length > 0) {
        roundsHtml = '<div style="margin-top: 6px;">' + rounds.map(r => `R${r.round_no}: W=${esc(r.winner)}, Dmg=${r.damage}`).join(' &bull; ') + '</div>';
      }
      const modal = document.getElementById('adminFightModal');
      const body = document.getElementById('adminFightModalBody');
      body.innerHTML = `
        <div><strong>Attacker:</strong> ${esc(f.attacker_name || f.attacker)} vs <strong>Defender:</strong> ${esc(f.defender_name || f.defender)}</div>
        <div><strong>Result:</strong> ${esc(f.winner)} won (${esc(f.rounds_a)}-${esc(f.rounds_d)}) &bull; <strong>Status:</strong> ${esc(f.status)} &bull; <strong>Rated:</strong> ${f.rated ? 'Yes' : 'No'}</div>
        <div style="margin-top: 8px; font-weight: 600;">Rating Events:</div>
        <div style="font-size: 0.85rem; color: #93c5fd;">${rEventsHtml || 'None'}</div>
        <div style="margin-top: 8px; font-weight: 600;">Rounds:</div>
        <div style="font-size: 0.85rem;">${roundsHtml || 'No round detail'}</div>
      `;
      modal.style.display = 'flex';
    } catch (e) {
      showMessage('Error opening fight detail: ' + e.message, true);
    }
  }
  function closeFightDetailModal() {
    document.getElementById('adminFightModal').style.display = 'none';
  }

  // Auto-refresh every 30 seconds
  setInterval(() => {
    loadDashboard();
    loadFlags();
    loadSuspiciousPairs();
    loadBursts();
    if (activeTab === 'ops') loadOperations();
    if (activeTab === 'logs') loadLogs();
  }, 30000);
</script>

<div id="adminFightModal" style="display:none; position:fixed; top:0; left:0; right:0; bottom:0; background:rgba(0,0,0,0.75); z-index:9999; align-items:center; justify-content:center;" onclick="if(event.target.id==='adminFightModal') closeFightDetailModal();">
  <div style="background:var(--card-bg); border:1px solid var(--border); border-radius:10px; padding:20px; max-width:550px; width:90%; max-height:80vh; overflow-y:auto;">
    <div style="display:flex; justify-content:space-between; align-items:center; margin-bottom:12px; border-bottom:1px solid var(--border); padding-bottom:8px;">
      <h3 style="font-size:1.1rem; color:#fff;" id="adminFightModalTitle">Fight Detail</h3>
      <button class="btn-sm" style="background:transparent; border:none; color:var(--text-muted); font-size:1.4rem; cursor:pointer;" onclick="closeFightDetailModal()">&times;</button>
    </div>
    <div id="adminFightModalBody"></div>
  </div>
</div>
</body>
</html>
"""


HISTORY_HTML = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, maximum-scale=1">
<title>Fight History - Tekken Mobile</title>
<style>
  :root {
    --bg: #0f1117;
    --card-bg: #181c25;
    --card-sub: #212735;
    --border: #2c3446;
    --text: #e2e8f0;
    --text-muted: #8b99ad;
    --primary: #3b82f6;
    --primary-hover: #2563eb;
    --win: #10b981;
    --win-bg: rgba(16, 185, 129, 0.15);
    --loss: #ef4444;
    --loss-bg: rgba(239, 68, 68, 0.15);
    --font: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Helvetica, Arial, sans-serif;
  }
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    background-color: var(--bg);
    color: var(--text);
    font-family: var(--font);
    line-height: 1.4;
    padding-bottom: 60px;
    -webkit-font-smoothing: antialiased;
  }
  .container {
    max-width: 600px;
    margin: 0 auto;
    padding: 12px;
  }
  .header-card {
    background: var(--card-bg);
    border: 1px solid var(--border);
    border-radius: 12px;
    padding: 16px;
    margin-bottom: 12px;
  }
  .player-info {
    display: flex;
    justify-content: space-between;
    align-items: center;
  }
  .player-name {
    font-size: 1.3rem;
    font-weight: 700;
    color: #fff;
  }
  .player-tag {
    font-size: 0.85rem;
    color: var(--text-muted);
  }
  .rating-display {
    text-align: right;
  }
  .rating-label {
    font-size: 0.75rem;
    text-transform: uppercase;
    color: var(--text-muted);
    font-weight: 600;
  }
  .rating-val {
    font-size: 1.6rem;
    font-weight: 800;
    color: #60a5fa;
  }
  .stats-row {
    display: flex;
    gap: 12px;
    margin-top: 12px;
    padding-top: 10px;
    border-top: 1px solid var(--border);
    font-size: 0.85rem;
  }
  .stat-col {
    flex: 1;
  }
  .stat-title {
    color: var(--text-muted);
    font-size: 0.75rem;
    margin-bottom: 2px;
  }
  .stat-value {
    font-weight: 600;
  }
  .chart-container {
    margin-top: 12px;
    height: 60px;
    width: 100%;
  }
  .away-banner {
    background: #1e293b;
    border: 1px solid #3b82f6;
    border-radius: 10px;
    padding: 12px 14px;
    margin-bottom: 12px;
    display: flex;
    justify-content: space-between;
    align-items: center;
    gap: 10px;
  }
  .away-text {
    font-size: 0.88rem;
    line-height: 1.35;
  }
  .away-actions {
    display: flex;
    gap: 6px;
    align-items: center;
    flex-shrink: 0;
  }
  .filter-tabs {
    display: flex;
    gap: 8px;
    margin-bottom: 12px;
    overflow-x: auto;
    padding-bottom: 4px;
  }
  .tab-btn {
    background: var(--card-bg);
    border: 1px solid var(--border);
    color: var(--text-muted);
    padding: 6px 14px;
    border-radius: 20px;
    font-size: 0.85rem;
    font-weight: 600;
    cursor: pointer;
    white-space: nowrap;
    transition: all 0.15s;
  }
  .tab-btn.active {
    background: var(--primary);
    color: #fff;
    border-color: var(--primary);
  }
  .fight-list {
    display: flex;
    flex-direction: column;
    gap: 8px;
  }
  .fight-card {
    background: var(--card-bg);
    border: 1px solid var(--border);
    border-radius: 10px;
    padding: 12px 14px;
    cursor: pointer;
    display: flex;
    align-items: center;
    justify-content: space-between;
    transition: background 0.15s, border-color 0.15s;
  }
  .fight-card:hover {
    border-color: #3b82f6;
  }
  .fight-card:active {
    background: var(--card-sub);
  }
  .fight-left {
    display: flex;
    align-items: center;
    gap: 10px;
  }
  .mode-icon {
    font-size: 1.25rem;
    width: 28px;
    text-align: center;
  }
  .res-badge {
    padding: 4px 8px;
    border-radius: 6px;
    font-weight: 700;
    font-size: 0.75rem;
    letter-spacing: 0.5px;
  }
  .res-win {
    background: var(--win-bg);
    color: var(--win);
    border: 1px solid var(--win);
  }
  .res-loss {
    background: var(--loss-bg);
    color: var(--loss);
    border: 1px solid var(--loss);
  }
  .res-draw {
    background: rgba(148, 163, 184, 0.15);
    color: #94a3b8;
    border: 1px solid #94a3b8;
  }
  .fight-meta {
    display: flex;
    flex-direction: column;
  }
  .opp-name {
    font-weight: 600;
    font-size: 0.95rem;
    color: #fff;
  }
  .fight-sub {
    font-size: 0.75rem;
    color: var(--text-muted);
    display: flex;
    gap: 6px;
    align-items: center;
    margin-top: 2px;
  }
  .tag-badge {
    padding: 2px 6px;
    border-radius: 4px;
    font-size: 0.7rem;
    font-weight: 600;
  }
  .tag-basic {
    background: #374151;
    color: #d1d5db;
  }
  .tag-unrated {
    background: #475569;
    color: #cbd5e1;
  }
  .tag-voided {
    background: #7f1d1d;
    color: #fca5a5;
  }
  .fight-right {
    text-align: right;
  }
  .rating-change {
    font-size: 0.95rem;
    font-weight: 700;
  }
  .change-pos { color: var(--win); }
  .change-neg { color: var(--loss); }
  .change-zero { color: var(--text-muted); }
  .rating-after {
    font-size: 0.75rem;
    color: var(--text-muted);
    margin-top: 2px;
  }
  .modal-overlay {
    display: none;
    position: fixed;
    top: 0; left: 0; right: 0; bottom: 0;
    background: rgba(0, 0, 0, 0.75);
    z-index: 1000;
    align-items: flex-end;
    justify-content: center;
  }
  .modal-overlay.open {
    display: flex;
  }
  .detail-sheet {
    background: var(--card-bg);
    border-top: 1px solid var(--border);
    border-radius: 16px 16px 0 0;
    width: 100%;
    max-width: 600px;
    max-height: 85vh;
    overflow-y: auto;
    padding: 20px 16px;
    box-shadow: 0 -4px 24px rgba(0,0,0,0.6);
  }
  .sheet-header {
    display: flex;
    justify-content: space-between;
    align-items: center;
    margin-bottom: 16px;
    padding-bottom: 10px;
    border-bottom: 1px solid var(--border);
  }
  .sheet-title {
    font-size: 1.15rem;
    font-weight: 700;
    color: #fff;
  }
  .close-btn {
    background: transparent;
    border: none;
    color: var(--text-muted);
    font-size: 1.5rem;
    cursor: pointer;
    line-height: 1;
    padding: 4px 8px;
  }
  .detail-section {
    background: var(--card-sub);
    border: 1px solid var(--border);
    border-radius: 8px;
    padding: 12px;
    margin-bottom: 12px;
  }
  .section-label {
    font-size: 0.75rem;
    text-transform: uppercase;
    letter-spacing: 0.5px;
    color: var(--text-muted);
    margin-bottom: 6px;
    font-weight: 700;
  }
  .explanation-text {
    font-size: 0.9rem;
    line-height: 1.45;
  }
  .rounds-table {
    width: 100%;
    border-collapse: collapse;
    font-size: 0.85rem;
    margin-top: 4px;
  }
  .rounds-table th, .rounds-table td {
    padding: 6px 8px;
    text-align: left;
    border-bottom: 1px solid var(--border);
  }
  .rounds-table th {
    color: var(--text-muted);
    font-size: 0.75rem;
  }
  .team-grid {
    display: flex;
    flex-direction: column;
    gap: 8px;
    font-size: 0.85rem;
  }
  .team-row {
    display: flex;
    flex-wrap: wrap;
    gap: 6px;
  }
  .fighter-chip {
    background: #1e293b;
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 4px 8px;
    font-size: 0.8rem;
  }
  .sheet-actions {
    display: flex;
    gap: 8px;
    margin-top: 16px;
  }
  .btn-report {
    background: #ef4444;
    color: #fff;
    border: none;
    border-radius: 6px;
    padding: 10px 16px;
    font-size: 0.9rem;
    font-weight: 600;
    cursor: pointer;
    flex: 1;
  }
  .btn-report:disabled {
    opacity: 0.5;
    cursor: not-allowed;
  }
  .btn-primary {
    background: var(--primary);
    color: #fff;
    border: none;
    border-radius: 6px;
    padding: 8px 14px;
    font-size: 0.85rem;
    font-weight: 600;
    cursor: pointer;
  }
  .btn-dismiss {
    background: transparent;
    border: 1px solid var(--border);
    color: var(--text-muted);
    border-radius: 6px;
    padding: 6px 10px;
    font-size: 0.8rem;
    cursor: pointer;
  }
  .report-box {
    display: none;
    margin-top: 10px;
    padding: 10px;
    background: #181c25;
    border: 1px solid var(--border);
    border-radius: 6px;
  }
  .report-box select, .report-box input {
    width: 100%;
    padding: 8px;
    background: #0f1117;
    border: 1px solid var(--border);
    border-radius: 4px;
    color: #fff;
    font-size: 0.85rem;
    margin-bottom: 8px;
  }
  .empty-state {
    text-align: center;
    padding: 40px 20px;
    color: var(--text-muted);
    font-size: 0.95rem;
  }
  .status-msg {
    margin-top: 8px;
    font-size: 0.85rem;
    font-weight: 600;
  }
</style>
</head>
<body>
<div class="container">
  <div class="header-card">
    <div class="player-info">
      <div>
        <div class="player-name" id="playerName">Loading...</div>
        <div class="player-tag" id="playerTag">#---</div>
      </div>
      <div class="rating-display">
        <div class="rating-label">Rating</div>
        <div class="rating-val" id="playerRating">---</div>
      </div>
    </div>
    <div class="stats-row">
      <div class="stat-col">
        <div class="stat-title">Attack Win Rate</div>
        <div class="stat-value" id="atkWinRate">--</div>
      </div>
      <div class="stat-col">
        <div class="stat-title">Defence Win Rate</div>
        <div class="stat-value" id="defWinRate">--</div>
      </div>
    </div>
    <div class="chart-container" id="ratingChartContainer"></div>
  </div>

  <div id="awayBanner" class="away-banner" style="display: none;">
    <div class="away-text" id="awayText"></div>
    <div class="away-actions">
      <button class="btn-primary" onclick="filterToDefences()">View</button>
      <button class="btn-dismiss" onclick="dismissAway()">Dismiss</button>
    </div>
  </div>

  <div class="filter-tabs">
    <button class="tab-btn active" data-mode="all" onclick="setFilter('all')">All</button>
    <button class="tab-btn" data-mode="dojo_attack" onclick="setFilter('dojo_attack')">⚔️ Attacks</button>
    <button class="tab-btn" data-mode="dojo_defence" onclick="setFilter('dojo_defence')">🛡️ Defences</button>
    <button class="tab-btn" data-mode="vs" onclick="setFilter('vs')">🥊 VS</button>
  </div>

  <div class="fight-list" id="fightList">
    <div class="empty-state">Loading fight history...</div>
  </div>
</div>

<div class="modal-overlay" id="detailModal" onclick="onModalOverlayClick(event)">
  <div class="detail-sheet" id="detailSheet">
    <div class="sheet-header">
      <div class="sheet-title" id="sheetTitle">Fight Detail</div>
      <button class="close-btn" onclick="closeDetail()">&times;</button>
    </div>
    <div id="sheetContent"></div>
  </div>
</div>

<script>
  function esc(s) {
    if (s === null || s === undefined) return '';
    return String(s)
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;')
      .replace(/'/g, '&#39;');
  }

  const token = new URLSearchParams(window.location.search).get('t') || '';
  let currentFilter = 'all';
  let activeFightId = null;

  async function apiPost(endpoint, body = {}) {
    const res = await fetch(endpoint, {
      method: 'POST',
      headers: {
        'Content-Type': 'application/json',
        'Authorization': 'Bearer ' + token
      },
      body: JSON.stringify(body)
    });
    if (!res.ok) {
      let msg = 'HTTP ' + res.status;
      try {
        const err = await res.json();
        if (err && err.error) msg = err.error;
      } catch (e) {}
      throw new Error(msg);
    }
    return res.json();
  }

  function formatTimeAgo(ts) {
    if (!ts) return '';
    const diff = Math.floor(Date.now() / 1000 - ts);
    if (diff < 60) return 'just now';
    if (diff < 3600) return Math.floor(diff / 60) + 'm ago';
    if (diff < 86400) return Math.floor(diff / 3600) + 'h ago';
    if (diff < 604800) return Math.floor(diff / 86400) + 'd ago';
    return new Date(ts * 1000).toLocaleDateString();
  }

  function renderRatingChart(points, currentRating) {
    const container = document.getElementById('ratingChartContainer');
    if (!points || points.length === 0) {
      container.innerHTML = '<div style="font-size: 0.75rem; color: var(--text-muted); text-align: center; padding-top: 15px;">30-Day Trend: Steady</div>';
      return;
    }
    const vals = points.map(p => p.rating);
    if (currentRating !== undefined && currentRating !== null) {
      vals.push(currentRating);
    }
    const min = Math.min(...vals) - 5;
    const max = Math.max(...vals) + 5;
    const range = (max - min) || 1;
    const w = 560;
    const h = 50;
    const pts = [];
    for (let i = 0; i < vals.length; i++) {
      const x = Math.round((i / Math.max(1, vals.length - 1)) * (w - 20) + 10);
      const y = Math.round(h - 8 - ((vals[i] - min) / range) * (h - 16));
      pts.push(x + ',' + y);
    }
    const polyline = pts.join(' ');
    container.innerHTML = `
      <svg viewBox="0 0 ${w} ${h}" style="width: 100%; height: 100%; overflow: visible;">
        <polyline fill="none" stroke="#3b82f6" stroke-width="2.5" stroke-linecap="round" stroke-linejoin="round" points="${polyline}" />
        ${pts.map((pt, idx) => {
          const [cx, cy] = pt.split(',');
          const isLast = idx === pts.length - 1;
          return `<circle cx="${cx}" cy="${cy}" r="${isLast ? 4 : 2}" fill="${isLast ? '#60a5fa' : '#3b82f6'}" />`;
        }).join('')}
      </svg>
    `;
  }

  async function loadAwaySummary() {
    try {
      const data = await apiPost('/v2/history/away', {});
      if (data && data.total > 0) {
        const sign = data.net_rating_change > 0 ? '+' : '';
        const banner = document.getElementById('awayBanner');
        const awayText = document.getElementById('awayText');
        awayText.innerHTML = `🛡️ <strong>While you were away:</strong> Attacked ${esc(data.total)} times (${esc(data.wins)}W / ${esc(data.losses)}L), Rating <strong>${sign}${esc(data.net_rating_change)}</strong>`;
        banner.style.display = 'flex';
      }
    } catch (e) {
      console.warn('Away summary check failed:', e.message);
    }
  }

  function dismissAway() {
    document.getElementById('awayBanner').style.display = 'none';
  }

  function filterToDefences() {
    dismissAway();
    setFilter('dojo_defence');
  }

  async function loadHistory(mode = currentFilter) {
    const listEl = document.getElementById('fightList');
    listEl.innerHTML = '<div class="empty-state">Loading fights...</div>';
    try {
      const data = await apiPost('/v2/history', { mode: mode, limit: 50 });
      if (data.player) {
        const pl = data.player;
        document.getElementById('playerName').textContent = pl.name || 'Fighter';
        document.getElementById('playerTag').textContent = pl.player_no ? ('#' + pl.player_no) : '';
        document.getElementById('playerRating').textContent = pl.rating !== undefined ? Math.round(pl.rating) : '---';
        const atkRate = pl.atk_fights > 0 ? Math.round((pl.atk_wins / pl.atk_fights) * 100) + '%' : 'N/A';
        const defRate = pl.def_fights > 0 ? Math.round((pl.def_wins / pl.def_fights) * 100) + '%' : 'N/A';
        document.getElementById('atkWinRate').textContent = `${pl.atk_wins}W / ${pl.atk_fights}F (${atkRate})`;
        document.getElementById('defWinRate').textContent = `${pl.def_wins}W / ${pl.def_fights}F (${defRate})`;
      }

      const fights = data.fights || [];
      if (fights.length === 0) {
        listEl.innerHTML = '<div class="empty-state">No fights recorded in this mode.</div>';
        return;
      }

      let html = '';
      for (const f of fights) {
        const isAtk = f.role === 'attacker';
        let modeIcon = '⚔️';
        if (!isAtk) modeIcon = '🛡️';
        if (f.mode === 'vs') modeIcon = '🥊';

        const isWin = f.result === 'WIN';
        const isLoss = f.result === 'LOSS';
        const resClass = isWin ? 'res-win' : (isLoss ? 'res-loss' : 'res-draw');

        let changeHtml = '';
        if (f.is_voided) {
          changeHtml = '<span class="tag-badge tag-voided">Voided</span>';
        } else if (f.is_unrated) {
          changeHtml = '<span class="tag-badge tag-unrated">Unrated</span>';
        } else {
          const delta = f.rating_change || 0;
          const deltaSign = delta > 0 ? '+' : '';
          const deltaClass = delta > 0 ? 'change-pos' : (delta < 0 ? 'change-neg' : 'change-zero');
          const afterText = f.rating_after !== null && f.rating_after !== undefined ? Math.round(f.rating_after) : '';
          changeHtml = `
            <div class="rating-change ${deltaClass}">${deltaSign}${esc(Math.round(delta * 10) / 10)}</div>
            ${afterText ? `<div class="rating-after">${esc(afterText)}</div>` : ''}
          `;
        }

        const tags = [];
        if (f.is_basic) tags.push('<span class="tag-badge tag-basic">Basic</span>');
        if (f.is_voided) tags.push('<span class="tag-badge tag-voided">Voided</span>');
        else if (f.is_unrated) tags.push('<span class="tag-badge tag-unrated">Unrated</span>');

        const timeAgo = formatTimeAgo(f.ended || f.started);

        html += `
          <div class="fight-card" onclick="openFightDetail(${f.fight_id})">
            <div class="fight-left">
              <div class="mode-icon">${modeIcon}</div>
              <span class="res-badge ${resClass}">${esc(f.result)}</span>
              <div class="fight-meta">
                <div class="opp-name">${esc(f.opponent_name || 'Opponent')}</div>
                <div class="fight-sub">
                  <span>${esc(f.score || '')}</span>
                  <span>&bull;</span>
                  <span>${esc(timeAgo)}</span>
                  ${tags.join(' ')}
                </div>
              </div>
            </div>
            <div class="fight-right">
              ${changeHtml}
            </div>
          </div>
        `;
      }
      listEl.innerHTML = html;
    } catch (e) {
      listEl.innerHTML = `<div class="empty-state" style="color: var(--loss);">${esc(e.message)}</div>`;
    }
  }

  async function loadRatingTrend() {
    try {
      const data = await apiPost('/v2/history/rating', { days: 30 });
      if (data && data.points) {
        renderRatingChart(data.points, data.current);
      }
    } catch (e) {
      console.warn('Rating trend fetch failed:', e.message);
    }
  }

  function setFilter(mode) {
    currentFilter = mode;
    document.querySelectorAll('.tab-btn').forEach(btn => {
      btn.classList.toggle('active', btn.dataset.mode === mode);
    });
    loadHistory(mode);
  }

  async function openFightDetail(fightId) {
    activeFightId = fightId;
    const modal = document.getElementById('detailModal');
    const content = document.getElementById('sheetContent');
    content.innerHTML = '<div style="padding: 30px; text-align: center; color: var(--text-muted);">Loading detail...</div>';
    modal.classList.add('open');

    try {
      const data = await apiPost('/v2/history/fight', { fight_id: fightId });
      if (!data || !data.ok) throw new Error('Detail not available');
      const f = data.fight;
      const r = data.rating || {};
      const exp = data.explanation || {};

      let currentNameNote = '';
      if (f.opponent_current_name && f.opponent_current_name !== f.opponent_name) {
        currentNameNote = ` <small style="color: var(--text-muted); font-size: 0.8rem;">(Now: ${esc(f.opponent_current_name)})</small>`;
      }

      const isWin = f.result === 'WIN';
      const isLoss = f.result === 'LOSS';
      const resClass = isWin ? 'res-win' : (isLoss ? 'res-loss' : 'res-draw');
      const timeStr = f.ended ? new Date(f.ended * 1000).toLocaleString() : (f.started ? new Date(f.started * 1000).toLocaleString() : '');

      let ratingSection = '';
      if (f.is_voided) {
        ratingSection = `
          <div class="detail-section">
            <div class="section-label">Rating Change</div>
            <div class="explanation-text" style="color: #fca5a5;">${esc(exp.summary || 'Fight removed by an admin: rating returned.')}</div>
          </div>
        `;
      } else if (f.is_unrated) {
        ratingSection = `
          <div class="detail-section">
            <div class="section-label">Rating Change</div>
            <div class="explanation-text" style="color: var(--text-muted);">${esc(exp.summary || 'Unrated fight: no rating change.')}</div>
          </div>
        `;
      } else {
        const delta = r.change || 0;
        const deltaSign = delta > 0 ? '+' : '';
        const deltaClass = delta > 0 ? 'change-pos' : (delta < 0 ? 'change-neg' : 'change-zero');
        let detailsHtml = '';
        if (exp.details && exp.details.length > 0) {
          detailsHtml = exp.details.map(d => `<li>${esc(d)}</li>`).join('');
        }
        ratingSection = `
          <div class="detail-section">
            <div class="section-label">Rating Breakdown</div>
            <div style="display: flex; justify-content: space-between; align-items: baseline; margin-bottom: 8px;">
              <span style="font-size: 1.1rem; font-weight: 700;" class="${deltaClass}">${deltaSign}${esc(delta)}</span>
              <span style="font-size: 0.85rem; color: var(--text-muted);">
                ${r.before !== null ? esc(Math.round(r.before * 10) / 10) : ''} &rarr; ${r.after !== null ? esc(Math.round(r.after * 10) / 10) : ''} (K=${esc(r.k || 32)})
              </span>
            </div>
            <ul class="explanation-text" style="padding-left: 18px; margin-top: 4px;">
              ${detailsHtml}
            </ul>
          </div>
        `;
      }

      let roundsSection = '';
      const rounds = data.rounds || [];
      if (rounds.length > 0) {
        let rowsHtml = '';
        for (const rd of rounds) {
          const rdWon = rd.winner === (f.is_attacker ? f.attacker : f.defender);
          rowsHtml += `
            <tr>
              <td>Round ${esc(rd.round_no)}</td>
              <td><span class="res-badge ${rdWon ? 'res-win' : 'res-loss'}" style="padding: 2px 6px;">${rdWon ? 'WIN' : 'LOSS'}</span></td>
              <td>${esc(rd.damage || 0)} dmg</td>
            </tr>
          `;
        }
        roundsSection = `
          <div class="detail-section">
            <div class="section-label">Rounds Detail</div>
            <table class="rounds-table">
              <thead><tr><th>Round</th><th>Result</th><th>Damage</th></tr></thead>
              <tbody>${rowsHtml}</tbody>
            </table>
          </div>
        `;
      } else if (f.is_basic) {
        roundsSection = `
          <div class="detail-section">
            <div class="section-label">Rounds Detail</div>
            <div style="font-size: 0.85rem; color: var(--text-muted);">Basic fight from older client version: no round detail recorded.</div>
          </div>
        `;
      }

      let teamsSection = '';
      const atkTeam = f.attacker_team;
      const defTeam = f.defender_team;
      if (atkTeam || defTeam) {
        let atkChips = '';
        if (atkTeam && atkTeam.fighters) {
          atkChips = atkTeam.fighters.map(ft => `<span class="fighter-chip">${esc(ft.name || ft.id || ft.productid || 'Fighter')} Lv.${esc(ft.level || (ft.characterInfo && ft.characterInfo.progression && ft.characterInfo.progression.level) || 1)}</span>`).join('');
        }
        let defChips = '';
        if (defTeam && defTeam.fighters) {
          defChips = defTeam.fighters.map(ft => `<span class="fighter-chip">${esc(ft.name || ft.id || ft.productid || 'Fighter')} Lv.${esc(ft.level || (ft.characterInfo && ft.characterInfo.progression && ft.characterInfo.progression.level) || 1)}</span>`).join('');
        }
        teamsSection = `
          <div class="detail-section">
            <div class="section-label">Teams</div>
            <div class="team-grid">
              ${atkChips ? `<div><strong style="font-size: 0.8rem; color: var(--text-muted);">Attacker Team:</strong><div class="team-row">${atkChips}</div></div>` : ''}
              ${defChips ? `<div><strong style="font-size: 0.8rem; color: var(--text-muted);">Defender Team:</strong><div class="team-row">${defChips}</div></div>` : ''}
            </div>
          </div>
        `;
      }

      content.innerHTML = `
        <div style="display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px;">
          <div>
            <div style="font-size: 1.1rem; font-weight: 700; color: #fff;">${esc(f.opponent_name || 'Opponent')}${currentNameNote}</div>
            <div style="font-size: 0.8rem; color: var(--text-muted);">${esc(timeStr)}</div>
          </div>
          <span class="res-badge ${resClass}" style="font-size: 0.9rem; padding: 6px 12px;">${esc(f.result)} (${esc(f.score)})</span>
        </div>

        ${ratingSection}
        ${roundsSection}
        ${teamsSection}

        <div class="sheet-actions">
          <button class="btn-report" id="btnOpenReport" onclick="toggleReportBox()">Report Fight</button>
        </div>

        <div class="report-box" id="reportBox">
          <div style="font-size: 0.85rem; font-weight: 600; margin-bottom: 6px; color: #fff;">Report to Admins</div>
          <select id="reportReasonSelect">
            <option value="Cheating / Impossible Damage">Cheating / Impossible Damage</option>
            <option value="Suspicious Win Trading">Suspicious Win Trading</option>
            <option value="Inappropriate Name">Inappropriate Name</option>
            <option value="Other">Other Reason</option>
          </select>
          <input type="text" id="reportReasonInput" placeholder="Additional details (optional)...">
          <div style="display: flex; gap: 8px;">
            <button class="btn-report" onclick="submitReport(${f.id})">Confirm Report</button>
            <button class="btn-dismiss" onclick="toggleReportBox(false)">Cancel</button>
          </div>
          <div id="reportStatus" class="status-msg"></div>
        </div>
      `;
    } catch (e) {
      content.innerHTML = `<div style="padding: 20px; color: var(--loss);">${esc(e.message)}</div>`;
    }
  }

  function toggleReportBox(show) {
    const box = document.getElementById('reportBox');
    if (!box) return;
    const isShowing = show !== undefined ? show : (box.style.display !== 'block');
    box.style.display = isShowing ? 'block' : 'none';
  }

  async function submitReport(fightId) {
    const sel = document.getElementById('reportReasonSelect');
    const inp = document.getElementById('reportReasonInput');
    const statusEl = document.getElementById('reportStatus');
    const reasonText = (sel.value + (inp.value.trim() ? ': ' + inp.value.trim() : '')).substring(0, 200);

    statusEl.textContent = 'Submitting report...';
    statusEl.style.color = '#60a5fa';

    try {
      await apiPost('/v2/history/report', { fight_id: fightId, reason: reasonText });
      statusEl.textContent = 'Fight reported successfully.';
      statusEl.style.color = 'var(--win)';
      const btn = document.getElementById('btnOpenReport');
      if (btn) {
        btn.disabled = true;
        btn.textContent = 'Reported';
      }
      setTimeout(() => toggleReportBox(false), 2000);
    } catch (e) {
      statusEl.textContent = 'Error: ' + e.message;
      statusEl.style.color = 'var(--loss)';
    }
  }

  function closeDetail() {
    document.getElementById('detailModal').classList.remove('open');
  }

  function onModalOverlayClick(e) {
    if (e.target.id === 'detailModal') {
      closeDetail();
    }
  }

  if (token) {
    loadHistory('all');
    loadAwaySummary();
    loadRatingTrend();
  } else {
    document.getElementById('fightList').innerHTML = '<div class="empty-state" style="color: var(--loss);">Missing authorization token. Open fight history from the game.</div>';
  }
</script>
</body>
</html>
"""


ADMIN_PROXY_HEADERS = (
    "X-Forwarded-For",
    "X-Real-IP",
    "Forwarded",
    "CF-Connecting-IP",
    "CF-Ray",
    "CF-IPCountry",
)


def is_admin_allowed(handler, admin_remote=False):
    if admin_remote:
        return True
    if handler.client_address[0] not in ("127.0.0.1", "::1"):
        return False
    for h in ADMIN_PROXY_HEADERS:
        if h in handler.headers:
            return False
    return True


def make_handler(store, trust_proxy, admin_remote=False, hub=None, allow_insecure_login=False):
    if admin_remote and store.admin_count() == 0:
        raise RuntimeError("cannot start with --admin-remote when no admins exist")

    target_hub = hub or getattr(store, "hub", None) or vs_ws.HUB
    store.hub = target_hub

    class Handler(BaseHTTPRequestHandler):
        server_version = "TekkenShared/1"
        protocol_version = "HTTP/1.1"
        is_secure = False
        hub = target_hub

        def is_admin_allowed(self):
            return is_admin_allowed(self, admin_remote=admin_remote)

        def get_admin_session_cookie(self):
            cookie_header = self.headers.get("Cookie", "")
            if not cookie_header:
                return None
            for part in cookie_header.split(";"):
                part = part.strip()
                if part.startswith("admin_session="):
                    val = part[len("admin_session="):].strip()
                    return val.strip('"\'')
            return None

        def is_request_secure(self):
            if getattr(self, "is_secure", False):
                return True
            if getattr(getattr(self, "server", None), "is_secure", False):
                return True
            if getattr(getattr(self, "server", None), "is_https", False):
                return True
            return False

        def is_https_client(self):
            """True when the player reached us over HTTPS: cloudflared on this machine says so."""
            if allow_insecure_login:
                return True
            if self.is_request_secure():
                return True
            if trust_proxy and self.client_address[0] in ("127.0.0.1", "::1"):
                if str(self.headers.get("X-Forwarded-Proto", "")).strip().lower() == "https":
                    return True
                if '"https"' in str(self.headers.get("Cf-Visitor", "")).replace(" ", ""):
                    return True
            return False

        def run_account(self, fn, body):
            """Account endpoints manage store.lock themselves (password hashing runs outside it)."""
            ip = self.client_ip()
            try:
                with store.lock:
                    allowed = store.ip_allow(ip, "req", RATE_PER_MIN, 60)
                    store.db.commit()
                if not allowed:
                    raise ApiError(429, "slow down")
                out = fn(store, body, ip, self.headers.get("Authorization", ""), self.is_https_client())
            except ApiError as e:
                return self.send_json(e.status, dict(e.extra, error=e.message))
            except Exception as e:
                sys.stderr.write("account endpoint error: %s\n" % type(e).__name__)
                return self.send_json(500, {"error": "internal"})
            return self.send_json(200, out)

        def client_ip(self):
            # Only a proxy on this machine (cloudflared) may set the client IP,
            # so LAN players can't fake theirs.
            if trust_proxy and self.client_address[0] in ("127.0.0.1", "::1"):
                fwd = self.headers.get("CF-Connecting-IP") or self.headers.get("X-Forwarded-For", "")
                if fwd:
                    return fwd.split(",")[0].strip()
            return self.client_address[0]

        def send_json(self, status, obj):
            data = json.dumps(obj, separators=(",", ":")).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def run_action(self, action_fn):
            ip = self.client_ip()
            try:
                with store.lock:
                    if not store.ip_allow(ip, "req", RATE_PER_MIN, 60):
                        store.db.commit()
                        raise ApiError(429, "slow down")
                    store.db.commit()
                    try:
                        out = action_fn()
                        store.db.commit()
                    except ApiError as e:
                        if e.keep:
                            store.db.commit()
                        else:
                            store.db.rollback()
                        raise
                    except Exception:
                        store.db.rollback()
                        raise
            except ApiError as e:
                mids = getattr(e, "closed_match_ids", None)
                if mids:
                    thub = getattr(self, "hub", None) or getattr(store, "hub", None) or vs_ws.HUB
                    thub.on_matches_closed(mids)
                return self.send_json(e.status, dict(e.extra, error=e.message))
            except Exception as e:  # noqa: BLE001
                clean_path = urlparse(self.path).path
                log_server("error", f"error on {clean_path}: {e!r}")
                return self.send_json(500, {"error": "server error"})

            if isinstance(out, dict) and "closed_match_ids" in out:
                closed_ids = out.pop("closed_match_ids")
                thub = getattr(self, "hub", None) or getattr(store, "hub", None) or vs_ws.HUB
                thub.on_matches_closed(closed_ids)

            if hasattr(out, "send"):
                return out.send(self)

            self.send_json(200, out)

        def check_update_gate(self, parsed):
            raw_build = self.headers.get("X-Client-Build")
            if raw_build is None or str(raw_build).strip() == "":
                params = parse_qs(parsed.query)
                b_list = params.get("build")
                if b_list:
                    raw_build = b_list[0]
            if raw_build is None or str(raw_build).strip() == "":
                return None
            try:
                build_num = int(raw_build)
                if build_num < 0:
                    build_num = 0
            except (ValueError, TypeError):
                build_num = 0

            with store.lock:
                up = store.get_client_update_settings()

            min_b = up["client_min_build"]
            if min_b > 0 and build_num < min_b:
                return {
                    "error": "update_required",
                    "text": up["client_update_text"],
                    "url": up["client_update_url"],
                }
            return None

        def do_GET(self):
            parsed = urlparse(self.path)
            path = parsed.path
            if path == "/v1/health":
                return self.send_json(200, {"ok": True, "version": VERSION})
            if path == "/v2/vs/ws":
                gate_err = self.check_update_gate(parsed)
                if gate_err:
                    return self.send_json(426, gate_err)
                ip = self.client_ip()
                with store.lock:
                    allowed = store.ip_allow(ip, "req", RATE_PER_MIN, 60)
                    store.db.commit()
                if not allowed:
                    return self.send_json(429, {"error": "slow down"})
                thub = getattr(self, "hub", None) or getattr(store, "hub", None) or vs_ws.HUB
                return vs_ws.serve(self, ip, hub=thub, store=store)
            if path in ("/admin", "/admin/") or path.startswith("/admin/"):
                if not self.is_admin_allowed():
                    return self.send_json(404, {"error": "not found"})
                if path == "/admin/login":
                    data = LOGIN_HTML.encode("utf-8")
                    self.send_response(200)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                    return

                # the gate reads the shared connection: hold store.lock like every other query
                with store.lock:
                    session_required = admin_remote or (store.admin_count() > 0)
                if session_required:
                    token = self.get_admin_session_cookie()
                    with store.lock:
                        admin_user = store.auth_admin_session(token)
                        store.db.commit()
                    if admin_user is None:
                        if path in ("/admin", "/admin/"):
                            if "text/html" in self.headers.get("Accept", ""):
                                self.send_response(302)
                                self.send_header("Location", "/admin/login")
                                self.send_header("Content-Length", "0")
                                self.end_headers()
                                return
                        return self.send_json(401, {"error": "unauthorized"})

                if path in ("/admin", "/admin/"):
                    data = ADMIN_HTML.encode("utf-8")
                    self.send_response(200)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                    return
                if path == "/admin/api/dashboard":
                    return self.run_action(lambda: store.admin_dashboard())
                if path == "/admin/api/flags":
                    params = parse_qs(parsed.query)
                    kind = params.get("kind", [None])[0]
                    return self.run_action(lambda: store.admin_flags(kind=kind))
                if path in ("/admin/api/suspicious-pairs", "/admin/api/suspicious_pairs"):
                    params = parse_qs(parsed.query)
                    days = params.get("days", [7])[0]
                    return self.run_action(lambda: store.admin_suspicious_pairs(days=days))
                if path in ("/admin/api/bursts", "/admin/api/account-bursts", "/admin/api/account_bursts"):
                    return self.run_action(lambda: store.admin_account_bursts())
                if path in ("/admin/api/players", "/admin/api/search"):
                    params = parse_qs(parsed.query)
                    q = params.get("q", [""])[0] or params.get("query", [""])[0] or params.get("search", [""])[0]
                    page = params.get("page", ["1"])[0]
                    sort = params.get("sort", ["rating"])[0]
                    order = params.get("order", ["desc"])[0]
                    return self.run_action(lambda: store.admin_search_players(q=q, page=page, sort=sort, order=order))
                if path in ("/admin/api/account", "/admin/api/player"):
                    params = parse_qs(parsed.query)
                    acc_id = params.get("id", [""])[0] or params.get("account_id", [""])[0]
                    return self.run_action(lambda: store.admin_account(acc_id))
                if path == "/admin/api/saves":
                    params = parse_qs(parsed.query)
                    q = params.get("q", [""])[0]
                    return self.run_action(lambda: saves.admin_list(store, q=q))
                if path == "/admin/api/account/save/view":
                    params = parse_qs(parsed.query)
                    acc_id = params.get("id", [""])[0] or params.get("account_id", [""])[0]
                    hid = params.get("history_id", [""])[0]
                    return self.run_action(lambda: saves.admin_view(store, acc_id,
                                                                    history_id=int(hid) if hid.isdigit() else None))
                if path == "/admin/api/account/saves":
                    params = parse_qs(parsed.query)
                    acc_id = params.get("id", [""])[0] or params.get("account_id", [""])[0]
                    return self.run_action(lambda: dict(saves.admin_saves(store, acc_id),
                                                        login=store.admin_login_info(acc_id)))
                if path == "/admin/api/notes":
                    params = parse_qs(parsed.query)
                    acc_id = params.get("id", [""])[0] or params.get("account_id", [""])[0]
                    return self.run_action(lambda: store.admin_get_notes(acc_id))
                if path == "/admin/api/logs":
                    params = parse_qs(parsed.query)
                    level = params.get("level", [None])[0]
                    return self.run_action(lambda: {"ok": True, "logs": store.get_logs(level=level)})
                if path == "/admin/api/backups":
                    return self.run_action(lambda: {"ok": True, "backups": store.list_backups()})
                if path == "/admin/api/settings":
                    return self.run_action(lambda: store.admin_settings())
                if path == "/admin/api/maintenance":
                    return self.run_action(lambda: {"ok": True, "maintenance": store.is_maintenance()})
                if path == "/admin/api/live-events":
                    return self.run_action(lambda: {"ok": True, "events": store._live_events_raw()})
                if path == "/admin/api/motd":
                    return self.run_action(lambda: {"ok": True, "motd": store.get_setting("motd", "")})
                if path == "/admin/api/messages":
                    return self.run_action(lambda: store.admin_get_messages())
                if path == "/admin/api/client-update":
                    return self.run_action(lambda: store.admin_client_update_get())
                if path == "/admin/api/fight":
                    params = parse_qs(parsed.query)
                    fid = params.get("id", [None])[0] or params.get("fight_id", [None])[0]
                    return self.run_action(lambda: store.admin_fight_detail(fid))
                if path == "/admin/api/seasons":
                    return self.run_action(lambda: store.admin_seasons_overview())
                if path in ("/admin/api/cups", "/admin/api/cup"):
                    return self.run_action(lambda: store.admin_cups_overview())
                if path in ("/admin/api/vs/matches", "/admin/api/vs/match"):
                    return self.run_action(lambda: store.admin_vs_matches())
                if path == "/admin/api/patches":
                    return self.run_action(lambda: store.get_patches_list())
                if path == "/admin/api/patch/table":
                    params = parse_qs(parsed.query)
                    name = params.get("name", [""])[0]
                    source = params.get("source", ["active"])[0]
                    def _serve_table():
                        data = store.get_patch_table(name, source=source)
                        return patches.RawResponse(
                            data,
                            content_type="application/json; charset=utf-8",
                            headers={"Content-Disposition": f'attachment; filename="{name}"'},
                        )
                    return self.run_action(_serve_table)
                return self.send_json(404, {"error": "not found"})

            if path in ("/cup", "/cup/") or path.startswith("/cup/"):
                parts = [p for p in path.split("/") if p]
                cup_id = parts[1] if len(parts) > 1 else None
                with store.lock:
                    html_data = store.render_cup_html(cup_id)
                data = html_data.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return

            if path in ("/ranked", "/ranked/"):
                data = ranked.render(store).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Cache-Control", "public, max-age=30")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return

            if path == "/halloffame":
                params = parse_qs(parsed.query)
                req_season = params.get("season", [None])[0]
                with store.lock:
                    html_data = store.render_hall_of_fame_html(req_season)
                data = html_data.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return

            if path == "/v2/cup/current":
                return self.run_action(lambda: store.cup_current_v2(auth=self.headers.get("Authorization", "")))
            if path.startswith("/v2/cup/"):
                cup_id = path[len("/v2/cup/"):].strip("/")
                return self.run_action(lambda: store.cup_detail_v2(cup_id))

            if path == "/v2/season/current":
                return self.run_action(lambda: store.season_current_v2(auth=self.headers.get("Authorization", "")))
            if path == "/v2/season/board":
                params = parse_qs(parsed.query)
                body = {k: v[0] for k, v in params.items()}
                return self.run_action(lambda: store.season_board_v2(body, auth=self.headers.get("Authorization", "")))
            if path == "/v2/season/history":
                return self.run_action(lambda: store.season_history_v2(auth=self.headers.get("Authorization", "")))

            if path == "/v2/me":
                return self.run_action(lambda: store.me_v2(self.headers.get("Authorization", "")))
            if path == "/v2/save":
                plain = parse_qs(parsed.query).get("plain", ["0"])[0] == "1"
                return self.run_action(lambda: saves.get_save(store, self.headers.get("Authorization", ""), plain=plain))
            if path == "/v2/live-events":
                return self.run_action(lambda: store.get_live_events_v2())
            if path == "/v2/news":
                params = parse_qs(parsed.query)
                raw_build = params.get("build", [None])[0]
                if raw_build is None:
                    raw_build = self.headers.get("X-Client-Build")
                return self.run_action(lambda: store.get_news_v2(raw_build))
            if path == "/v2/patch/manifest":
                params = parse_qs(parsed.query)
                raw_build = params.get("build", [None])[0]
                if raw_build is None:
                    raw_build = self.headers.get("X-Client-Build")
                return self.run_action(lambda: store.get_patch_manifest(raw_build))
            if path == "/v2/patch/file":
                params = parse_qs(parsed.query)
                raw_v = params.get("v", [None])[0]
                name = params.get("name", [None])[0]
                def _serve_patch_file():
                    try:
                        vid = int(raw_v)
                    except (ValueError, TypeError):
                        raise ApiError(404, "file not found")
                    info = store.is_patch_file_allowed(vid, name)
                    if not info:
                        raise ApiError(404, "file not found")
                    return patches.StreamFileResponse(
                        info["path"],
                        content_type="application/octet-stream",
                        headers={"X-Sha256": info["sha256"]},
                    )
                return self.run_action(_serve_patch_file)
            if path == "/v2/vs/leaderboard":
                return self.run_action(lambda: store.vs_leaderboard())
            if path == "/v2/vs/history":
                return self.run_action(lambda: store.vs_history(auth=self.headers.get("Authorization", "")))
            if path == "/history":
                params = parse_qs(parsed.query)
                tok = params.get("t", [None])[0]
                auth_h = self.headers.get("Authorization", "")
                if not tok and auth_h:
                    parts = auth_h.strip().split()
                    if len(parts) == 2 and parts[0].lower() == "bearer":
                        tok = parts[1]
                if not tok:
                    return self.send_json(401, {"error": "missing token"})
                with store.lock:
                    try:
                        acc = store.auth_history(f"Bearer {tok}")
                    except ApiError:
                        acc = None
                if acc is None:
                    return self.send_json(401, {"error": "invalid or expired token"})
                data = HISTORY_HTML.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
            self.send_json(404, {"error": "not found"})

        def do_POST(self):
            parsed = urlparse(self.path)
            path = parsed.path
            is_admin = path == "/admin" or path.startswith("/admin/")

            try:
                n = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                n = -1
            max_limit = 180_000_000 if path == "/admin/api/patch/publish" else MAX_BODY
            if n < 0 or n > max_limit:
                self.close_connection = True
                return self.send_json(413, {"error": "body too large"})
            raw = self.rfile.read(n)

            if is_admin:
                if not self.is_admin_allowed():
                    return self.send_json(404, {"error": "not found"})
                if path != "/admin/api/login" and str(self.headers.get("X-Admin", "")).strip() != "1":
                    return self.send_json(403, {"error": "forbidden"})

            try:
                body = json.loads(raw or b"{}")
                if not isinstance(body, dict):
                    raise ValueError
            except ValueError:
                return self.send_json(400, {"error": "bad json"})

            if is_admin:
                if path == "/admin/api/login":
                    try:
                        with store.lock:
                            out = store.admin_login(body.get("name"), body.get("password"))
                            store.db.commit()
                    except ApiError as e:
                        if e.keep:
                            with store.lock:
                                store.db.commit()
                        return self.send_json(e.status, dict(e.extra, error=e.message))

                    cookie = f"admin_session={out['token']}; HttpOnly; SameSite=Strict; Path=/admin"
                    if self.is_request_secure():
                        cookie += "; Secure"
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Set-Cookie", cookie)
                    data = json.dumps({"ok": True, "admin": out["admin"]}).encode()
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                    return

                # the gate reads the shared connection: hold store.lock like every other query
                with store.lock:
                    session_required = admin_remote or (store.admin_count() > 0)
                admin_name = "local"
                if session_required:
                    token = self.get_admin_session_cookie()
                    with store.lock:
                        admin_name = store.auth_admin_session(token)
                        store.db.commit()
                    if admin_name is None:
                        return self.send_json(401, {"error": "unauthorized"})

                if path == "/admin/api/logout":
                    token = self.get_admin_session_cookie()
                    if token:
                        with store.lock:
                            store.delete_admin_session(token)
                            store.db.commit()
                    cookie = "admin_session=; HttpOnly; SameSite=Strict; Path=/admin; Max-Age=0"
                    if self.is_request_secure():
                        cookie += "; Secure"
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Set-Cookie", cookie)
                    data = json.dumps({"ok": True}).encode()
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                    return

                if path == "/admin/api/flag/review":
                    return self.run_action(lambda: store.admin_review_flag(body, admin=admin_name))
                elif path == "/admin/api/ban":
                    return self.run_action(lambda: store.admin_ban(body, admin=admin_name))
                elif path == "/admin/api/unban":
                    return self.run_action(lambda: store.admin_unban(body, admin=admin_name))
                elif path in ("/admin/api/shadow-ban", "/admin/api/shadow_ban", "/admin/api/account/shadow-ban"):
                    return self.run_action(lambda: store.admin_shadow_ban(body, admin=admin_name))
                elif path in ("/admin/api/rename", "/admin/api/account/rename"):
                    return self.run_action(lambda: store.admin_rename(body, admin=admin_name))
                elif path in ("/admin/api/rating/reset", "/admin/api/reset-rating", "/admin/api/reset_rating", "/admin/api/account/reset-rating"):
                    return self.run_action(lambda: store.admin_reset_rating(body, admin=admin_name))
                elif path == "/admin/api/fight/void":
                    return self.run_action(lambda: store.admin_void_fight(body, admin=admin_name))
                elif path in ("/admin/api/fights/bulk-void", "/admin/api/fight/bulk-void", "/admin/api/fights/bulk_void", "/admin/api/account/void-wins"):
                    return self.run_action(lambda: store.admin_bulk_void(body, admin=admin_name))
                elif path in ("/admin/api/account/delete", "/admin/api/delete-account", "/admin/api/account/gdpr-delete"):
                    return self.run_action(lambda: store.admin_delete_account(body, admin=admin_name))
                elif path in ("/admin/api/notes", "/admin/api/account/note"):
                    return self.run_action(lambda: store.admin_add_note(body, admin=admin_name))
                elif path == "/admin/api/account/save/restore":
                    return self.run_action(lambda: saves.restore(store, str(body.get("account_id", "")),
                                                                 body.get("history_id", 0), admin=admin_name))
                elif path == "/admin/api/account/save/edit":
                    return self.run_action(lambda: saves.admin_edit(store, str(body.get("account_id", "")), body,
                                                                    admin=admin_name))
                elif path == "/admin/api/account/save/upload":
                    return self.run_action(lambda: saves.admin_upload(store, str(body.get("account_id", "")),
                                                                      body.get("text"), admin=admin_name))
                elif path == "/admin/api/account/save/copy":
                    return self.run_action(lambda: saves.admin_copy(store, str(body.get("account_id", "")),
                                                                    body.get("target"), admin=admin_name))
                elif path == "/admin/api/account/save/delete":
                    return self.run_action(lambda: saves.admin_delete(store, str(body.get("account_id", "")),
                                                                      admin=admin_name))
                elif path == "/admin/api/account/reset-code":
                    return self.run_action(lambda: accounts.issue_reset_code(store, str(body.get("account_id", "")),
                                                                             admin=admin_name))
                elif path in ("/admin/api/sessions/revoke", "/admin/api/account/revoke-sessions"):
                    return self.run_action(lambda: store.admin_revoke_sessions(body, admin=admin_name))
                elif path == "/admin/api/backup":
                    return self.run_action(lambda: store.create_backup(admin=admin_name))
                elif path == "/admin/api/maintenance":
                    is_enabled = body.get("enabled")
                    if is_enabled is None:
                        with store.lock:
                            is_enabled = not store.is_maintenance()
                    return self.run_action(lambda: store.set_maintenance(bool(is_enabled), admin=admin_name))
                elif path == "/admin/api/live-events":
                    return self.run_action(lambda: store.admin_set_live_events(body, admin=admin_name))
                elif path in ("/admin/api/motd", "/admin/api/announcement"):
                    text = body.get("motd") if "motd" in body else body.get("announcement", "")
                    return self.run_action(lambda: store.set_motd(text, admin=admin_name))
                elif path == "/admin/api/message/create":
                    return self.run_action(lambda: store.admin_message_create(body, admin=admin_name))
                elif path == "/admin/api/message/update":
                    return self.run_action(lambda: store.admin_message_update(body, admin=admin_name))
                elif path == "/admin/api/message/end":
                    return self.run_action(lambda: store.admin_message_end(body, admin=admin_name))
                elif path == "/admin/api/message/delete":
                    return self.run_action(lambda: store.admin_message_delete(body, admin=admin_name))
                elif path == "/admin/api/client-update":
                    return self.run_action(lambda: store.set_client_update_settings(body, admin=admin_name))
                elif path == "/admin/api/season/close":
                    return self.run_action(lambda: store.admin_season_close_now(admin=admin_name))
                elif path == "/admin/api/season/hold":
                    return self.run_action(lambda: store.admin_season_hold(body, admin=admin_name))
                elif path == "/admin/api/season/regrant":
                    return self.run_action(lambda: store.admin_season_regrant(body, admin=admin_name))
                elif path in ("/admin/api/cup/create", "/admin/api/cups/create"):
                    return self.run_action(lambda: store.admin_cup_create(body, admin=admin_name))
                elif path in ("/admin/api/cup/cancel", "/admin/api/cups/cancel"):
                    return self.run_action(lambda: store.admin_cup_cancel(body, admin=admin_name))
                elif path in ("/admin/api/cup/advance", "/admin/api/cups/advance"):
                    return self.run_action(lambda: store.admin_cup_advance(body, admin=admin_name))
                elif path in ("/admin/api/vs/action", "/admin/api/vs/resolve", "/admin/api/vs/match/action"):
                    return self.run_action(lambda: store.admin_vs_match_action(body, admin=admin_name))
                elif path == "/admin/api/patch/publish":
                    return self.run_action(lambda: store.patch_publish(body, admin=admin_name))
                elif path == "/admin/api/patch/activate":
                    vid = body.get("version_id")
                    return self.run_action(lambda: store.patch_activate(vid, admin=admin_name))
                elif path == "/admin/api/patch/disable":
                    return self.run_action(lambda: store.patch_disable(admin=admin_name))
                else:
                    return self.send_json(404, {"error": "not found"})

            if path in ("/v2/fight/start", "/v2/fight/end", "/v2/vs/result"):
                gate_err = self.check_update_gate(parsed)
                if gate_err:
                    return self.send_json(426, gate_err)

            if path in accounts.ROUTES:
                return self.run_account(accounts.ROUTES[path], body)
            if path == "/v2/save/put":
                return self.run_action(lambda: saves.put_save(store, body, self.headers.get("Authorization", "")))
            if path == "/v2/save/stash":
                return self.run_action(lambda: saves.stash_save(store, body, self.headers.get("Authorization", "")))

            fn = ROUTES.get(path)
            if fn is None:
                return self.send_json(404, {"error": "not found"})

            ip = self.client_ip()
            auth_header = self.headers.get("Authorization", "")
            if fn in (Store.register, Store.auth_device):
                action = lambda: fn(store, body, ip)
            elif fn is Store.me_v2:
                action = lambda: store.me_v2(auth_header)
            elif fn in (Store.fight_start_v2, Store.fight_end_v2, Store.leaderboard_v2,
                        Store.history_v2, Store.history_fight_v2, Store.history_away_v2,
                        Store.history_report_v2, Store.history_rating_v2, Store.history_token_v2,
                        Store.season_current_v2, Store.season_board_v2, Store.season_history_v2,
                        Store.badge_show_v2, Store.cup_current_v2, Store.cup_optout_v2,
                        Store.vs_result, Store.vs_history):
                action = lambda: fn(store, body, auth_header)
            elif fn is Store.vs_leaderboard:
                action = lambda: fn(store)
            else:
                action = lambda: fn(store, body)
            self.run_action(action)


        def log_message(self, fmt, *args):
            cmd = getattr(self, "command", None) or "REQ"
            raw_path = getattr(self, "path", "")
            clean_path = urlparse(raw_path).path if raw_path else ""
            status = None
            if len(args) >= 2:
                try:
                    status = int(args[1])
                except (ValueError, TypeError):
                    try:
                        status = int(args[0])
                    except (ValueError, TypeError):
                        status = args[1]
            elif len(args) == 1:
                try:
                    status = int(args[0])
                except (ValueError, TypeError):
                    status = args[0]
            status_str = str(status) if status is not None else "-"
            line = f"{cmd} {clean_path} {status_str}"
            level = "info"
            if isinstance(status, int):
                if status >= 500:
                    level = "error"
                elif status >= 400:
                    level = "warn"
                store.record_request(status)
            log_server(level, line)

    return Handler


def start_stats_daemon(store, interval=3600, stop_event=None):
    def loop():
        while stop_event is None or not stop_event.is_set():
            try:
                with store.lock:
                    try:
                        store.update_stats_daily()
                        store.db.commit()
                    except Exception:
                        store.db.rollback()
                        raise
            except Exception as e:
                log_server("error", f"stats daemon error: {e}")
            if stop_event is not None:
                stop_event.wait(interval)
            else:
                time.sleep(interval)

    t = threading.Thread(target=loop, daemon=True)
    t.start()
    return t


def start_season_daemon(store, interval=60, stop_event=None):
    def loop():
        while stop_event is None or not stop_event.is_set():
            try:
                with store.lock:
                    try:
                        store.check_season_rollover()
                    except Exception:
                        # Never leave a half-done rollover open for the next request to commit.
                        store.db.rollback()
                        raise
            except Exception as e:
                log_server("error", f"season daemon error: {e}")
            if stop_event is not None:
                stop_event.wait(interval)
            else:
                time.sleep(interval)
    t = threading.Thread(target=loop, daemon=True, name="season-daemon")
    t.start()
    return t


def start_cup_daemon(store, interval=60, stop_event=None):
    def loop():
        while stop_event is None or not stop_event.is_set():
            try:
                with store.lock:
                    try:
                        store.tick_cups()
                        store.db.commit()
                    except Exception:
                        store.db.rollback()
                        raise
            except Exception as e:
                log_server("error", f"cup daemon error: {e}")
            if stop_event is not None:
                stop_event.wait(interval)
            else:
                time.sleep(interval)
    t = threading.Thread(target=loop, daemon=True, name="cup-daemon")
    t.start()
    return t


def start_vs_sweep_daemon(store, interval=15, stop_event=None, hub=None):
    def loop():
        while stop_event is None or not stop_event.is_set():
            try:
                closed_ids = []
                with store.lock:
                    try:
                        closed_ids = store.sweep_vs_matches(return_ids=True)
                        store.db.commit()
                    except Exception:
                        store.db.rollback()
                        raise
                if closed_ids:
                    thub = hub or getattr(store, "hub", None) or vs_ws.HUB
                    thub.on_matches_closed(closed_ids)
            except Exception as e:
                log_server("error", f"vs sweep daemon error: {e}")
            if stop_event is not None:
                stop_event.wait(interval)
            else:
                time.sleep(interval)
    t = threading.Thread(target=loop, daemon=True, name="vs-sweep-daemon")
    t.start()
    return t


def start_backup_daemon(store, stop_event=None):
    def loop():
        while stop_event is None or not stop_event.is_set():
            try:
                now_ts = now()
                lt = time.localtime(now_ts)
                today_4am = time.mktime((lt.tm_year, lt.tm_mon, lt.tm_mday, 4, 0, 0, lt.tm_wday, lt.tm_yday, lt.tm_isdst))
                if today_4am > now_ts:
                    target_ts = today_4am
                else:
                    target_ts = today_4am + 86400
                wait_seconds = max(1.0, target_ts - now_ts)
                if stop_event is not None:
                    if stop_event.wait(wait_seconds):
                        break
                else:
                    time.sleep(wait_seconds)
                store.nightly_backup()
            except Exception as e:
                log_server("error", f"backup daemon error: {e}")
                if stop_event is not None:
                    stop_event.wait(60)
                else:
                    time.sleep(60)

    t = threading.Thread(target=loop, daemon=True)
    t.start()
    return t


def main():
    if os.name == "posix":
        # Keep the database, WAL, secret key, patch files and backups private to
        # the service account, whatever the umask of the caller was.
        os.umask(0o077)

    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--version", action="version", version=f"tekken-server {VERSION}")
    ap.add_argument("--host", default="0.0.0.0", help="address to listen on (default all)")
    ap.add_argument("--port", type=int, default=17500)
    ap.add_argument("--db", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "tekken.db"))
    ap.add_argument("--secret", default=SECRET_FILE, help="path to 32-byte secret key file")
    ap.add_argument("--trust-proxy", action="store_true",
                    help="use X-Forwarded-For for rate limits (only behind your own reverse proxy)")
    ap.add_argument("--ban", metavar="PLAYER_ID", help="ban a player and exit")
    ap.add_argument("--unban", metavar="PLAYER_ID", help="unban a player and exit")
    ap.add_argument("--add-admin", metavar="NAME",
                    help="add an admin user (or reset an existing one's password) and exit")
    ap.add_argument("--password-stdin", action="store_true",
                    help="with --add-admin: read the password from one stdin line instead of prompting")
    ap.add_argument("--remove-admin", metavar="NAME", help="remove an admin user and exit")
    ap.add_argument("--admin-remote", action="store_true", help="allow remote access to admin routes")
    ap.add_argument("--allow-insecure-login", action="store_true",
                    help="accept passwords over plain HTTP (LAN testing only, never on the public server)")
    ap.add_argument("--season-status", action="store_true", help="show current season status and exit")
    ap.add_argument("--season-close-now", action="store_true", help="close current season immediately and exit")
    ap.add_argument("--season-regrant", type=int, metavar="N", help="regrant badges for season N and exit")
    ap.add_argument("--season-hold", metavar="PLAYER_NO", help="hold season rewards for a player and exit")
    ap.add_argument("--patch-base", default=None, help="path to APK tekkenoffline base directory")
    args = ap.parse_args()

    def cli_error(message):
        if store is not None:
            store.close()
        sys.stderr.write(f"Error: {message}\n")
        sys.exit(1)

    store = None
    try:
        store = Store(args.db, secret=args.secret, patch_base=args.patch_base)
    except (RuntimeError, OSError, sqlite3.Error) as e:
        cli_error(str(e))
    if args.add_admin:
        name = args.add_admin.strip()
        if not name:
            cli_error("admin name cannot be empty")
        if args.password_stdin:
            p1 = sys.stdin.readline().rstrip("\r\n")
        else:
            p1 = getpass.getpass("Password: ")
            p2 = getpass.getpass("Confirm password: ")
            if p1 != p2:
                cli_error("passwords do not match")
        if not p1:
            cli_error("password cannot be empty")
        try:
            store.add_admin(name, p1)
        except ValueError as e:
            cli_error(str(e))
        store.close()
        print(f"admin '{name}' added")
        return

    if args.remove_admin:
        name = args.remove_admin.strip()
        if not name:
            cli_error("admin name cannot be empty")
        store.remove_admin(name)
        store.close()
        print(f"admin '{name}' removed")
        return

    if args.ban or args.unban:
        pid = args.ban or args.unban
        try:
            if args.ban:
                store.admin_ban(pid)
            else:
                store.admin_unban(pid)
        except ApiError as e:
            cli_error(e.message)
        store.db.commit()
        store.close()
        print(("banned " if args.ban else "unbanned ") + pid)
        return

    if args.admin_remote:
        if store.admin_count() == 0:
            cli_error("cannot start with --admin-remote when no admins exist. Create an admin first with --add-admin.")

    if args.season_status:
        st = store.get_season_status()
        if not st.get("active"):
            print("No active season.")
        else:
            print(f"Season {st['season_id']}: {st['name']} [{st['state']}]")
            print(f"Window: {st['starts_str']} to {st['ends_str']}")
            print(f"Participants: {st['total_participants']}, Qualified: {st['qualified_count']}")
            if st["top3"]:
                print("Top 3:")
                for i, p in enumerate(st["top3"]):
                    print(f"  {i+1}. {p['name']} - {round(p['rating'], 1)}")
        store.close()
        return

    if args.season_close_now:
        try:
            res = store.admin_season_close_now()
        except ApiError as e:
            cli_error(e.message)
        store.close()
        print(f"Season {res['closed_season_id']} closed. Next season {res['next_season_id']} opened.")
        return

    if args.season_regrant is not None:
        try:
            res = store.admin_season_regrant(args.season_regrant)
        except ApiError as e:
            cli_error(e.message)
        store.close()
        print(f"Season {args.season_regrant} rewards regranted ({res['granted_count']} badges granted).")
        return

    if args.season_hold:
        try:
            res = store.admin_season_hold(args.season_hold)
        except ApiError as e:
            cli_error(e.message)
        store.close()
        print(f"Player #{res['player_no']} reward held for season {res['season_id']}.")
        return

    try:
        srv = ThreadingHTTPServer(
            (args.host, args.port),
            make_handler(store, args.trust_proxy, admin_remote=args.admin_remote,
                         allow_insecure_login=args.allow_insecure_login),
        )
    except OSError as e:
        # Nothing has started yet, so a plain close is enough.
        store.close()
        sys.stderr.write(f"Error: cannot listen on {args.host}:{args.port}: {e}\n")
        sys.exit(1)

    stop_event = threading.Event()
    daemons = [
        start_stats_daemon(store, stop_event=stop_event),
        start_backup_daemon(store, stop_event=stop_event),
        start_season_daemon(store, stop_event=stop_event),
        start_cup_daemon(store, stop_event=stop_event),
        start_vs_sweep_daemon(store, stop_event=stop_event),
    ]

    def request_shutdown(signum, frame):
        # serve_forever() runs in this thread, so shutdown() has to run elsewhere.
        threading.Thread(target=srv.shutdown, name="shutdown", daemon=True).start()

    for sig_name in ("SIGTERM", "SIGINT"):
        sig = getattr(signal, sig_name, None)
        if sig is None:
            continue
        try:
            signal.signal(sig, request_shutdown)
        except (ValueError, OSError):
            pass

    print(f"Tekken shared server listening on http://{args.host}:{args.port}  (db: {args.db})", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        # systemd sends SIGTERM on stop/restart: stop the daemons, finish the
        # in-flight DB work, checkpoint the WAL and close cleanly.
        stop_event.set()
        try:
            srv.server_close()
        except Exception:
            pass
        for t in daemons:
            t.join(timeout=2.0)
        with store.lock:
            store.close()
        print("Tekken shared server stopped", flush=True)


if __name__ == "__main__":
    main()
