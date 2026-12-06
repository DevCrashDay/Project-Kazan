import hashlib
import hmac
import io
import json
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

# Ensure tekken-server directory is on sys.path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import server
from server import (
    ApiError,
    Store,
    RULE_VERSION,
    START_RATING,
    ELO_K,
    VERSION,
    make_handler,
    load_or_create_secret,
    ADMIN_PROXY_HEADERS,
    is_admin_allowed,
    start_stats_daemon,
    generate_inline_svg,
    hash_admin_password,
    verify_admin_password,
    LOGIN_HTML,
    ADMIN_HTML,
    HISTORY_HTML,
    ADMIN_SESSION_TTL_S,
    ADMIN_LOCKOUT_TTL_S,
)


class TestServerStore(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.NamedTemporaryFile(delete=False, suffix=".db")
        self.tmp.close()
        self.db_path = self.tmp.name
        self.store = None

    def tearDown(self):
        import shutil
        if self.store is not None:
            self.store.db.close()
            self.store = None
        for path in (self.db_path, f"{self.db_path}-wal", f"{self.db_path}-shm"):
            if os.path.exists(path):
                try:
                    os.remove(path)
                except OSError:
                    pass
        logs_dir = os.path.join(os.path.dirname(self.db_path), "vs_logs")
        if os.path.isdir(logs_dir):
            shutil.rmtree(logs_dir, ignore_errors=True)

    def test_three_round_fight_grouping(self):
        """A 3-round fight produces one fights row and three fight_rounds rows."""
        self.store = Store(self.db_path)
        reg_a = self.store.register({"playerId": "alice", "name": "Alice"}, "127.0.0.1")
        reg_b = self.store.register({"playerId": "bob", "name": "Bob"}, "127.0.0.1")
        tok_a = reg_a["token"]
        tok_b = reg_b["token"]

        # Bob sets up a dojo team with 3 fighters
        bob_dojo = {
            "fighters": [
                {"productid": "paul", "characterInfo": {"progression": {"level": 10}}},
                {"productid": "law", "characterInfo": {"progression": {"level": 12}}},
                {"productid": "jin", "characterInfo": {"progression": {"level": 15}}},
            ]
        }
        self.store.put_dojo({"playerId": "bob", "token": tok_b, "dojo": bob_dojo})

        # Alice requests opponents and gets Bob with 3 rounds
        opps = self.store.opponents({"playerId": "alice", "token": tok_a})
        self.assertEqual(len(opps["opponents"]), 1)
        self.assertEqual(opps["opponents"][0]["playerid"], "bob")

        # Round 1: Alice wins
        r1 = self.store.result({"playerId": "alice", "token": tok_a, "defender": "bob", "win": True, "damage": 500})
        self.assertIn("ratingBefore", r1)
        self.assertIn("ratingAfter", r1)

        # Round 2: Bob wins (Alice loses)
        r2 = self.store.result({"playerId": "alice", "token": tok_a, "defender": "bob", "win": False, "damage": 300})

        # Round 3: Alice wins
        r3 = self.store.result({"playerId": "alice", "token": tok_a, "defender": "bob", "win": True, "damage": 700})

        # Round 4 should fail as the offer only had 3 rounds
        with self.assertRaises(ApiError) as ctx:
            self.store.result({"playerId": "alice", "token": tok_a, "defender": "bob", "win": True, "damage": 100})
        self.assertEqual(ctx.exception.status, 409)

        # Check fights table: exactly 1 row
        fights = self.store.q("SELECT * FROM fights").fetchall()
        self.assertEqual(len(fights), 1)
        fight = fights[0]
        self.assertEqual(fight["mode"], "dojo")
        self.assertEqual(fight["attacker"], "alice")
        self.assertEqual(fight["defender"], "bob")
        self.assertEqual(fight["attacker_name"], "Alice")
        self.assertEqual(fight["defender_name"], "Bob")
        self.assertEqual(fight["rounds_a"], 2)
        self.assertEqual(fight["rounds_d"], 1)
        self.assertEqual(fight["winner"], "alice")
        self.assertEqual(fight["rated"], 1)
        self.assertEqual(fight["status"], "ok")
        self.assertGreaterEqual(fight["ended"], fight["started"])
        self.assertEqual(json.loads(fight["defender_team"]), bob_dojo)

        # Check fight_rounds table: exactly 3 rows
        rounds = self.store.q("SELECT * FROM fight_rounds ORDER BY round_no ASC").fetchall()
        self.assertEqual(len(rounds), 3)

        self.assertEqual(rounds[0]["fight_id"], fight["id"])
        self.assertEqual(rounds[0]["round_no"], 1)
        self.assertEqual(rounds[0]["winner"], "alice")
        self.assertEqual(rounds[0]["damage"], 500)

        self.assertEqual(rounds[1]["fight_id"], fight["id"])
        self.assertEqual(rounds[1]["round_no"], 2)
        self.assertEqual(rounds[1]["winner"], "bob")
        self.assertEqual(rounds[1]["damage"], 300)

        self.assertEqual(rounds[2]["fight_id"], fight["id"])
        self.assertEqual(rounds[2]["round_no"], 3)
        self.assertEqual(rounds[2]["winner"], "alice")
        self.assertEqual(rounds[2]["damage"], 700)

    def test_rating_events_sum_equals_rating(self):
        """SUM(after - before) over rating_events equals players.rating (within 1e-6)."""
        self.store = Store(self.db_path)
        reg_a = self.store.register({"playerId": "p1", "name": "P1"}, "127.0.0.1")
        reg_b = self.store.register({"playerId": "p2", "name": "P2"}, "127.0.0.1")
        tok_a = reg_a["token"]
        tok_b = reg_b["token"]

        self.store.put_dojo({
            "playerId": "p2",
            "token": tok_b,
            "dojo": {"fighters": [{"productid": "f1"}, {"productid": "f2"}]},
        })
        self.store.opponents({"playerId": "p1", "token": tok_a})

        self.store.result({"playerId": "p1", "token": tok_a, "defender": "p2", "win": True, "damage": 100})
        self.store.result({"playerId": "p1", "token": tok_a, "defender": "p2", "win": False, "damage": 150})

        for pid in ("p1", "p2"):
            p_row = self.store.q("SELECT rating FROM players WHERE id=?", (pid,)).fetchone()
            event_sum = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (pid,)).fetchone()[0]
            self.assertAlmostEqual(p_row["rating"], event_sum, places=6)

    def test_floor_fix_defender_at_rating_five(self):
        """Defender at rating 5 loses at most 5, attacker gains the same."""
        self.store = Store(self.db_path)
        reg_a = self.store.register({"playerId": "p_atk", "name": "Attacker"}, "127.0.0.1")
        reg_d = self.store.register({"playerId": "p_def", "name": "Defender"}, "127.0.0.1")
        tok_a = reg_a["token"]
        tok_d = reg_d["token"]

        # Set both ratings to 5.0 so raw delta is ~16.0 > 5.0
        self.store.q("UPDATE players SET rating=5.0 WHERE id='p_atk'")
        self.store.q("UPDATE rating_events SET after=5.0 WHERE player='p_atk' AND fight_id IS NULL")
        self.store.q("UPDATE players SET rating=5.0 WHERE id='p_def'")
        self.store.q("UPDATE rating_events SET after=5.0 WHERE player='p_def' AND fight_id IS NULL")
        self.store.put_dojo({"playerId": "p_def", "token": tok_d, "dojo": {"fighters": [{"productid": "f1"}]}})
        self.store.opponents({"playerId": "p_atk", "token": tok_a})

        # Attacker wins
        res = self.store.result({"playerId": "p_atk", "token": tok_a, "defender": "p_def", "win": True, "damage": 200})

        ra = self.store.q("SELECT rating FROM players WHERE id='p_atk'").fetchone()[0]
        rd = self.store.q("SELECT rating FROM players WHERE id='p_def'").fetchone()[0]

        # Defender loses exactly 5.0 and lands at 0.0; attacker gains exactly 5.0 and lands at 10.0
        self.assertAlmostEqual(rd, 0.0, places=6)
        self.assertAlmostEqual(ra, 10.0, places=6)
        self.assertEqual(res["ratingBefore"], 5)
        self.assertEqual(res["ratingAfter"], 10)

        # Check rating_events reason_codes contain 'floor'
        rev_d = self.store.q("SELECT * FROM rating_events WHERE player='p_def' AND fight_id IS NOT NULL").fetchone()
        rev_a = self.store.q("SELECT * FROM rating_events WHERE player='p_atk' AND fight_id IS NOT NULL").fetchone()

        codes_d = json.loads(rev_d["reason_codes"])
        codes_a = json.loads(rev_a["reason_codes"])

        self.assertIn("floor", codes_d)
        self.assertIn("loss", codes_d)
        self.assertIn("floor", codes_a)
        self.assertIn("win", codes_a)

        self.assertAlmostEqual(rev_d["before"], 5.0, places=6)
        self.assertAlmostEqual(rev_d["after"], 0.0, places=6)
        self.assertAlmostEqual(rev_a["before"], 5.0, places=6)
        self.assertAlmostEqual(rev_a["after"], 10.0, places=6)

        # Telescoping property still holds
        for pid in ("p_atk", "p_def"):
            p_rating = self.store.q("SELECT rating FROM players WHERE id=?", (pid,)).fetchone()[0]
            e_sum = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (pid,)).fetchone()[0]
            self.assertAlmostEqual(p_rating, e_sum, places=6)

    def test_floor_fix_attacker_at_rating_five(self):
        """Attacker at rating 5 loses at most 5, defender gains the same."""
        self.store = Store(self.db_path)
        reg_a = self.store.register({"playerId": "p_atk", "name": "Attacker"}, "127.0.0.1")
        reg_d = self.store.register({"playerId": "p_def", "name": "Defender"}, "127.0.0.1")
        tok_a = reg_a["token"]
        tok_d = reg_d["token"]

        self.store.q("UPDATE players SET rating=5.0 WHERE id='p_atk'")
        self.store.q("UPDATE rating_events SET after=5.0 WHERE player='p_atk' AND fight_id IS NULL")
        self.store.q("UPDATE players SET rating=5.0 WHERE id='p_def'")
        self.store.q("UPDATE rating_events SET after=5.0 WHERE player='p_def' AND fight_id IS NULL")
        self.store.put_dojo({"playerId": "p_def", "token": tok_d, "dojo": {"fighters": [{"productid": "f1"}]}})
        self.store.opponents({"playerId": "p_atk", "token": tok_a})

        # Attacker loses
        res = self.store.result({"playerId": "p_atk", "token": tok_a, "defender": "p_def", "win": False, "damage": 50})

        ra = self.store.q("SELECT rating FROM players WHERE id='p_atk'").fetchone()[0]
        rd = self.store.q("SELECT rating FROM players WHERE id='p_def'").fetchone()[0]

        self.assertAlmostEqual(ra, 0.0, places=6)
        self.assertAlmostEqual(rd, 10.0, places=6)

        rev_a = self.store.q("SELECT * FROM rating_events WHERE player='p_atk' AND fight_id IS NOT NULL").fetchone()
        rev_d = self.store.q("SELECT * FROM rating_events WHERE player='p_def' AND fight_id IS NOT NULL").fetchone()

        codes_a = json.loads(rev_a["reason_codes"])
        codes_d = json.loads(rev_d["reason_codes"])

        self.assertIn("floor", codes_a)
        self.assertIn("loss", codes_a)
        self.assertIn("floor", codes_d)
        self.assertIn("win", codes_d)

    def test_baseline_preexisting_player(self):
        """Pre-existing player without rating_events gets a baseline event on startup."""
        # Create database manually with pre-existing player
        conn = sqlite3.connect(self.db_path)
        conn.execute(
            """
            CREATE TABLE players (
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
                banned INTEGER NOT NULL DEFAULT 0
            );
            """
        )
        conn.execute(
            "INSERT INTO players (id, token, name, created, last_seen, rating) VALUES ('old_user', 'tok123', 'OldUser', 1000.0, 1000.0, 1420.5)"
        )
        conn.commit()
        conn.close()

        # Instantiate Store on the existing db
        self.store = Store(self.db_path)

        events = self.store.q("SELECT * FROM rating_events WHERE player='old_user'").fetchall()
        self.assertEqual(len(events), 1)
        ev = events[0]
        self.assertEqual(ev["before"], 0.0)
        self.assertEqual(ev["after"], 1420.5)
        self.assertIsNone(ev["fight_id"])
        self.assertIsNone(ev["expected"])
        self.assertIsNone(ev["k"])
        self.assertEqual(json.loads(ev["reason_codes"]), ["baseline"])
        self.assertEqual(ev["rule_version"], RULE_VERSION)

        # SUM(after - before) == rating
        e_sum = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player='old_user'").fetchone()[0]
        self.assertAlmostEqual(e_sum, 1420.5, places=6)

        # Re-initializing Store should not insert a second baseline event
        self.store.db.close()
        self.store = Store(self.db_path)
        events2 = self.store.q("SELECT * FROM rating_events WHERE player='old_user'").fetchall()
        self.assertEqual(len(events2), 1)

    def test_old_database_upgrades_without_errors(self):
        """Old database without new tables/columns upgrades without errors."""
        conn = sqlite3.connect(self.db_path)
        conn.executescript(
            """
            CREATE TABLE players (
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
                banned INTEGER NOT NULL DEFAULT 0
            );
            CREATE TABLE ai (
                owner TEXT NOT NULL,
                fighter TEXT NOT NULL,
                blob TEXT NOT NULL,
                updated REAL NOT NULL,
                PRIMARY KEY (owner, fighter)
            );
            CREATE TABLE offers (
                attacker TEXT NOT NULL,
                defender TEXT NOT NULL,
                expires REAL NOT NULL,
                rounds_left INTEGER NOT NULL,
                PRIMARY KEY (attacker, defender)
            );
            CREATE TABLE ip_events (
                ip TEXT NOT NULL,
                kind TEXT NOT NULL,
                at REAL NOT NULL
            );
            """
        )
        conn.commit()
        conn.close()

        # Store initialization upgrades schema
        self.store = Store(self.db_path)

        # Verify new tables exist
        tables = [r[0] for r in self.store.q("SELECT name FROM sqlite_master WHERE type='table'").fetchall()]
        self.assertIn("fights", tables)
        self.assertIn("fight_rounds", tables)
        self.assertIn("rating_events", tables)

        # Verify offers has fight_id column
        cols = [r["name"] for r in self.store.q("PRAGMA table_info(offers)").fetchall()]
        self.assertIn("fight_id", cols)

        # Test running a full fight on the upgraded database
        reg_b = self.store.register({"playerId": "b", "name": "B"}, "127.0.0.1")
        self.store.put_dojo({"playerId": "b", "token": reg_b["token"], "dojo": {"fighters": [{"productid": "f1"}]}})
        reg_a = self.store.register({"playerId": "a", "name": "A"}, "127.0.0.1")
        self.store.opponents({"playerId": "a", "token": reg_a["token"]})
        res = self.store.result({"playerId": "a", "token": reg_a["token"], "defender": "b", "win": True, "damage": 100})
        self.assertIn("ratingBefore", res)
        self.assertIn("ratingAfter", res)

    def test_no_ip_or_device_data_in_new_tables(self):
        """No IPs or device data in the new tables."""
        self.store = Store(self.db_path)
        for tbl in ("fights", "fight_rounds", "rating_events"):
            cols = [r["name"].lower() for r in self.store.q(f"PRAGMA table_info({tbl})").fetchall()]
            for col in cols:
                self.assertNotIn("ip", col)
                self.assertNotIn("device", col)

    def test_tied_fight_winner_is_none(self):
        """When round wins are tied, fights.winner is NULL (None)."""
        self.store = Store(self.db_path)
        reg_a = self.store.register({"playerId": "a", "name": "A"}, "127.0.0.1")
        reg_b = self.store.register({"playerId": "b", "name": "B"}, "127.0.0.1")
        tok_a = reg_a["token"]
        tok_b = reg_b["token"]

        self.store.put_dojo({
            "playerId": "b",
            "token": tok_b,
            "dojo": {"fighters": [{"productid": "f1"}, {"productid": "f2"}]},
        })
        self.store.opponents({"playerId": "a", "token": tok_a})

        # Round 1: Attacker A wins
        self.store.result({"playerId": "a", "token": tok_a, "defender": "b", "win": True, "damage": 100})
        f1 = self.store.q("SELECT winner, rounds_a, rounds_d FROM fights").fetchone()
        self.assertEqual(f1["winner"], "a")
        self.assertEqual(f1["rounds_a"], 1)
        self.assertEqual(f1["rounds_d"], 0)

        # Round 2: Attacker A loses (B wins) -> 1-1 tie
        self.store.result({"playerId": "a", "token": tok_a, "defender": "b", "win": False, "damage": 100})
        f2 = self.store.q("SELECT winner, rounds_a, rounds_d FROM fights").fetchone()
        self.assertIsNone(f2["winner"])
        self.assertEqual(f2["rounds_a"], 1)
        self.assertEqual(f2["rounds_d"], 1)

    def test_v2_auth_known_device_returns_v1_credentials(self):
        """A known device gets the account's v1 id + token, so Dojo calls use the account,
        not a PlayFabId from a save restored from another phone."""
        self.store = Store(self.db_path)
        dev = "b2" * 32
        self.store.auth_device({"device": dev, "build": 100}, ip="1.2.3.4")
        res = self.store.auth_device({"device": dev, "build": 100}, ip="1.2.3.4")
        dev_hash = hmac.new(self.store.secret, dev.encode(), hashlib.sha256).hexdigest()
        acc_id = self.store.q("SELECT account_id FROM devices WHERE device_hash=?", (dev_hash,)).fetchone()[0]
        p_tok = self.store.q("SELECT token FROM players WHERE id=?", (acc_id,)).fetchone()[0]
        self.assertEqual(res["v1_id"], acc_id)
        self.assertEqual(res["v1_token"], p_tok)
        # and that pair passes /v1 auth
        self.store.put_dojo({"playerId": res["v1_id"], "token": res["v1_token"],
                             "dojo": {"fighters": [{"characterInfo": {"progression": {"level": 1}}}]}})

    def test_v2_auth_new_device(self):
        """POST /v2/auth/device creates account, device, session, and recovery code."""
        self.store = Store(self.db_path)
        dev = "a1" * 32
        res = self.store.auth_device({"device": dev, "build": 100}, ip="1.2.3.4")

        self.assertIn("token", res)
        self.assertIn("recovery_code", res)
        self.assertEqual(len(res["token"]), 64)
        self.assertEqual(len(res["recovery_code"]), 32)

        # Verify device record
        dev_hash = hmac.new(self.store.secret, dev.encode(), hashlib.sha256).hexdigest()
        dev_row = self.store.q("SELECT * FROM devices WHERE device_hash=?", (dev_hash,)).fetchone()
        self.assertIsNotNone(dev_row)
        self.assertEqual(dev_row["bound_at"], 0)
        self.assertEqual(dev_row["attested"], 0)

        # Verify account record
        acc_row = self.store.q("SELECT * FROM accounts WHERE id=?", (dev_row["account_id"],)).fetchone()
        self.assertIsNotNone(acc_row)
        self.assertEqual(acc_row["player_no"], 1)
        self.assertEqual(acc_row["rating"], START_RATING)
        self.assertEqual(acc_row["status"], "ok")
        expected_rec_hash = hashlib.sha256(res["recovery_code"].encode()).hexdigest()
        self.assertEqual(acc_row["recovery_hash"], expected_rec_hash)

        # Verify session record
        tok_hash = hashlib.sha256(res["token"].encode()).hexdigest()
        sess_row = self.store.q("SELECT * FROM sessions WHERE token_hash=?", (tok_hash,)).fetchone()
        self.assertIsNotNone(sess_row)
        self.assertEqual(sess_row["account_id"], acc_row["id"])
        self.assertEqual(sess_row["device_hash"], dev_hash)

        # Authenticate via /v2/me
        me = self.store.me_v2(f"Bearer {res['token']}")
        self.assertEqual(me["player_no"], 1)
        self.assertEqual(me["name"], "Fighter")
        self.assertEqual(me["rating"], START_RATING)

    def test_v2_auth_reinstall_same_device(self):
        """Reinstalling on the same device issues a fresh token and revokes older tokens."""
        self.store = Store(self.db_path)
        dev = "b2" * 32
        res1 = self.store.auth_device({"device": dev})
        tok1 = res1["token"]
        self.assertIn("recovery_code", res1)

        # Second call simulating reinstall
        res2 = self.store.auth_device({"device": dev})
        tok2 = res2["token"]
        self.assertNotIn("recovery_code", res2)
        self.assertNotEqual(tok1, tok2)

        # Older token is revoked
        with self.assertRaises(ApiError) as ctx:
            self.store.me_v2(f"Bearer {tok1}")
        self.assertEqual(ctx.exception.status, 401)

        # Fresh token succeeds for the same account
        me = self.store.me_v2(f"Bearer {tok2}")
        self.assertEqual(me["player_no"], 1)
        self.assertEqual(me["rating"], START_RATING)

        # Only one active session for this device
        dev_hash = hmac.new(self.store.secret, dev.encode(), hashlib.sha256).hexdigest()
        sessions = self.store.q("SELECT * FROM sessions WHERE device_hash=?", (dev_hash,)).fetchall()
        self.assertEqual(len(sessions), 1)

    def test_v2_auth_recovery(self):
        """Recovering binds a new device to the old account, retires old bindings, and issues a new token."""
        self.store = Store(self.db_path)
        dev1 = "c3" * 32
        res1 = self.store.auth_device({"device": dev1})
        tok1 = res1["token"]
        rec = res1["recovery_code"]

        # Modify old account data
        self.store.q("UPDATE accounts SET name='Champion', rating=1450.0 WHERE player_no=1")

        # Recover onto device 2
        dev2 = "d4" * 32
        res2 = self.store.auth_recover({"recovery_code": rec, "device": dev2})
        tok2 = res2["token"]

        # Device 2 has access to the updated account
        me = self.store.me_v2(f"Bearer {tok2}")
        self.assertEqual(me["player_no"], 1)
        self.assertEqual(me["name"], "Champion")
        self.assertEqual(me["rating"], 1450.0)

        # Old token on device 1 is revoked
        with self.assertRaises(ApiError) as ctx:
            self.store.me_v2(f"Bearer {tok1}")
        self.assertEqual(ctx.exception.status, 401)

        # Old device 1 binding is retired
        dev1_hash = hmac.new(self.store.secret, dev1.encode(), hashlib.sha256).hexdigest()
        self.assertIsNone(self.store.q("SELECT * FROM devices WHERE device_hash=?", (dev1_hash,)).fetchone())

        # Device 2 is bound with bound_at set
        dev2_hash = hmac.new(self.store.secret, dev2.encode(), hashlib.sha256).hexdigest()
        dev2_row = self.store.q("SELECT * FROM devices WHERE device_hash=?", (dev2_hash,)).fetchone()
        self.assertIsNotNone(dev2_row)
        self.assertGreater(dev2_row["bound_at"], 0)

    def test_v2_rebind_lock(self):
        """An account bound by recovery cannot be recovered again to another device for 7 days."""
        self.store = Store(self.db_path)
        dev_a = "11" * 32
        res_a = self.store.auth_device({"device": dev_a})
        rec = res_a["recovery_code"]

        # Device B recovers account
        dev_b = "22" * 32
        res_b = self.store.auth_recover({"recovery_code": rec, "device": dev_b})
        self.assertIn("token", res_b)

        # Device C tries to recover the same account within 7 days -> locked (403)
        dev_c = "33" * 32
        with self.assertRaises(ApiError) as ctx:
            self.store.auth_recover({"recovery_code": rec, "device": dev_c})
        self.assertEqual(ctx.exception.status, 403)
        self.assertIn("rebind", ctx.exception.message)

        # Fast forward time past 7 days (7 days + 10 seconds)
        self.store.q("UPDATE accounts SET last_recovered=? WHERE player_no=1", (time.time() - (7 * 86400 + 10),))

        # Rebinding to Device C now succeeds
        res_c = self.store.auth_recover({"recovery_code": rec, "device": dev_c})
        self.assertIn("token", res_c)
        me = self.store.me_v2(f"Bearer {res_c['token']}")
        self.assertEqual(me["player_no"], 1)

    def test_v2_ip_limit(self):
        """Max 3 new accounts per IP per day; known devices and other IPs are unaffected."""
        self.store = Store(self.db_path)
        ip = "192.0.2.10"

        # 3 new accounts from ip succeed
        res1 = self.store.auth_device({"device": "e1" * 32}, ip=ip)
        res2 = self.store.auth_device({"device": "e2" * 32}, ip=ip)
        res3 = self.store.auth_device({"device": "e3" * 32}, ip=ip)
        self.assertIn("token", res1)
        self.assertIn("token", res2)
        self.assertIn("token", res3)

        # 4th new account from same ip is blocked
        with self.assertRaises(ApiError) as ctx:
            self.store.auth_device({"device": "e4" * 32}, ip=ip)
        self.assertEqual(ctx.exception.status, 429)

        # Known device logging in from same ip is NOT blocked
        relog = self.store.auth_device({"device": "e1" * 32}, ip=ip)
        self.assertIn("token", relog)

        # Another IP can register new accounts
        other_ip_res = self.store.auth_device({"device": "e4" * 32}, ip="192.0.2.20")
        self.assertIn("token", other_ip_res)

    def test_v2_bad_and_expired_token(self):
        """Malformed, missing, invalid, or expired tokens return 401; active tokens renew on use."""
        self.store = Store(self.db_path)

        # Missing or invalid headers
        with self.assertRaises(ApiError) as ctx:
            self.store.me_v2("")
        self.assertEqual(ctx.exception.status, 401)

        with self.assertRaises(ApiError) as ctx:
            self.store.me_v2("Bearer non_existent_token_123")
        self.assertEqual(ctx.exception.status, 401)

        with self.assertRaises(ApiError) as ctx:
            self.store.auth_bearer("Token some_token")
        self.assertEqual(ctx.exception.status, 401)

        # Expired token
        res = self.store.auth_device({"device": "f5" * 32})
        tok = res["token"]
        tok_hash = hashlib.sha256(tok.encode()).hexdigest()
        self.store.q("UPDATE sessions SET expires=? WHERE token_hash=?", (time.time() - 100, tok_hash))

        with self.assertRaises(ApiError) as ctx:
            self.store.me_v2(f"Bearer {tok}")
        self.assertEqual(ctx.exception.status, 401)
        # Expired session is deleted from sessions table
        self.assertIsNone(self.store.q("SELECT * FROM sessions WHERE token_hash=?", (tok_hash,)).fetchone())

        # Valid token renews expiry on use
        res2 = self.store.auth_device({"device": "f6" * 32})
        tok2 = res2["token"]
        tok2_hash = hashlib.sha256(tok2.encode()).hexdigest()
        # Set expiry to 500 seconds from now
        self.store.q("UPDATE sessions SET expires=? WHERE token_hash=?", (time.time() + 500, tok2_hash))
        self.store.me_v2(f"Bearer {tok2}")
        renewed = self.store.q("SELECT expires FROM sessions WHERE token_hash=?", (tok2_hash,)).fetchone()
        self.assertGreater(renewed["expires"], time.time() + 29 * 86400)

        # Bare token without 'Bearer ' is rejected
        with self.assertRaises(ApiError) as ctx:
            self.store.auth_bearer(tok2)
        self.assertEqual(ctx.exception.status, 401)

    def test_v2_migration_keeps_ratings(self):
        """Migration copies every players row into accounts, keeping id, name, rating, and fight stats."""
        conn = sqlite3.connect(self.db_path)
        conn.executescript(
            """
            CREATE TABLE players (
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
                banned INTEGER NOT NULL DEFAULT 0
            );
            INSERT INTO players (id, token, name, created, last_seen, rating, atk_fights, atk_wins, atk_damage, def_fights, def_wins, def_damage_taken, power, best_fighter, banned)
            VALUES ('p_one', 'tok1', 'PlayerOne', 100.0, 200.0, 1650.5, 10, 8, 4500, 5, 2, 2200, 9999, 'jin', 0),
                   ('p_two', 'tok2', 'PlayerTwo', 150.0, 250.0, 820.0, 4, 1, 900, 8, 7, 1500, 5000, 'paul', 1);
            """
        )
        conn.commit()
        conn.close()

        # Initializing Store runs migration
        self.store = Store(self.db_path)

        accs = self.store.q("SELECT * FROM accounts ORDER BY player_no ASC").fetchall()
        self.assertEqual(len(accs), 2)

        a1, a2 = accs[0], accs[1]
        self.assertEqual(a1["id"], "p_one")
        self.assertEqual(a1["player_no"], 1)
        self.assertEqual(a1["name"], "PlayerOne")
        self.assertEqual(a1["rating"], 1650.5)
        self.assertEqual(a1["atk_fights"], 10)
        self.assertEqual(a1["atk_wins"], 8)
        self.assertEqual(a1["atk_damage"], 4500)
        self.assertEqual(a1["def_fights"], 5)
        self.assertEqual(a1["def_wins"], 2)
        self.assertEqual(a1["def_damage_taken"], 2200)
        self.assertEqual(a1["power"], 9999)
        self.assertEqual(a1["best_fighter"], "jin")
        self.assertEqual(a1["status"], "ok")

        self.assertEqual(a2["id"], "p_two")
        self.assertEqual(a2["player_no"], 2)
        self.assertEqual(a2["name"], "PlayerTwo")
        self.assertEqual(a2["rating"], 820.0)
        self.assertEqual(a2["status"], "banned")

        # /v1 routes and players table continue working unchanged
        me_v1 = self.store.me({"playerId": "p_one", "token": "tok1"})
        self.assertEqual(me_v1["name"], "PlayerOne")
        self.assertEqual(me_v1["rating"], 1650.5)

    def test_v2_http_routes(self):
        """HTTP endpoints POST /v2/auth/device, GET /v2/me, and POST /v2/auth/recover function over wire."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        handler_cls = make_handler(self.store, False)
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler_cls)
        port = server.server_address[1]
        t = threading.Thread(target=server.serve_forever, daemon=True)
        t.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            # 1. POST /v2/auth/device
            body = json.dumps({"device": "77" * 32, "build": 1}).encode()
            conn.request("POST", "/v2/auth/device", body, {"Content-Type": "application/json"})
            resp = conn.getresponse()
            self.assertEqual(resp.status, 200)
            data = json.loads(resp.read().decode())
            token = data["token"]
            recovery_code = data["recovery_code"]

            # 2. GET /v2/me with Bearer token
            conn.request("GET", "/v2/me", headers={"Authorization": f"Bearer {token}"})
            resp = conn.getresponse()
            self.assertEqual(resp.status, 200)
            me_data = json.loads(resp.read().decode())
            self.assertEqual(me_data["player_no"], 1)
            self.assertEqual(me_data["name"], "Fighter")
            self.assertEqual(me_data["rating"], 1000.0)

            # 3. POST /v2/auth/recover
            recover_body = json.dumps({"recovery_code": recovery_code, "device": "88" * 32}).encode()
            conn.request("POST", "/v2/auth/recover", recover_body, {"Content-Type": "application/json"})
            resp = conn.getresponse()
            self.assertEqual(resp.status, 200)
            rec_data = json.loads(resp.read().decode())
            self.assertIn("token", rec_data)
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_v2_secret_creation_and_persistence(self):
        """Server secret is 32 random bytes, created on first run, and persisted."""
        with tempfile.TemporaryDirectory() as tmp_dir:
            sec_file = os.path.join(tmp_dir, "custom_secret.key")
            self.assertFalse(os.path.exists(sec_file))

            # First run creates it
            key1 = load_or_create_secret(sec_file)
            self.assertEqual(len(key1), 32)
            self.assertTrue(os.path.exists(sec_file))

            # Second run re-uses existing
            key2 = load_or_create_secret(sec_file)
            self.assertEqual(key1, key2)

    def test_v2_banned_account(self):
        """Banned accounts cannot authenticate via device, recovery, or token."""
        self.store = Store(self.db_path)
        dev = "99" * 32
        res = self.store.auth_device({"device": dev})
        tok = res["token"]
        rec = res["recovery_code"]

        # Ban account
        self.store.q("UPDATE accounts SET status='banned' WHERE player_no=1")

        # 1. Bearer auth blocked
        with self.assertRaises(ApiError) as ctx:
            self.store.me_v2(f"Bearer {tok}")
        self.assertEqual(ctx.exception.status, 403)

        # 2. Re-login blocked
        with self.assertRaises(ApiError) as ctx:
            self.store.auth_device({"device": dev})
        self.assertEqual(ctx.exception.status, 403)

        # 3. Recovery blocked
        with self.assertRaises(ApiError) as ctx:
            self.store.auth_recover({"recovery_code": rec, "device": "aa" * 32})
        self.assertEqual(ctx.exception.status, 403)

    def test_v2_claim_legacy_account(self):
        """Migrated v1 player claims account on /v2 using legacy_id and legacy_token."""
        conn = sqlite3.connect(self.db_path)
        conn.execute(
            """
            CREATE TABLE players (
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
                banned INTEGER NOT NULL DEFAULT 0
            );
            """
        )
        conn.execute(
            "INSERT INTO players (id, token, name, created, last_seen, rating) "
            "VALUES ('legacy_alice', 'alice_secret', 'Alice', 100.0, 100.0, 1550.0)"
        )
        conn.commit()
        conn.close()

        self.store = Store(self.db_path)

        # 1. Bad legacy credentials fail with 401
        with self.assertRaises(ApiError) as ctx:
            self.store.auth_device({
                "device": "44" * 32,
                "legacy_id": "legacy_alice",
                "legacy_token": "wrong_secret",
            })
        self.assertEqual(ctx.exception.status, 401)

        # 2. Valid legacy credentials claim account
        res = self.store.auth_device({
            "device": "44" * 32,
            "legacy_id": "legacy_alice",
            "legacy_token": "alice_secret",
        })
        self.assertIn("token", res)
        self.assertIn("recovery_code", res)
        self.assertEqual(res["player_no"], 1)

        # 3. Access account with the new token
        me = self.store.me_v2(f"Bearer {res['token']}")
        self.assertEqual(me["player_no"], 1)
        self.assertEqual(me["name"], "Alice")
        self.assertEqual(me["rating"], 1550.0)

        # 4. Account now has a device, so attempting to claim again fails with 409
        with self.assertRaises(ApiError) as ctx:
            self.store.auth_device({
                "device": "55" * 32,
                "legacy_id": "legacy_alice",
                "legacy_token": "alice_secret",
            })
        self.assertEqual(ctx.exception.status, 409)

    def test_v2_ip_purge_24h(self):
        """IP events older than 24 hours are globally purged on every ip_allow call."""
        self.store = Store(self.db_path)
        old_time = time.time() - (25 * 3600)
        self.store.q("INSERT INTO ip_events (ip, kind, at) VALUES ('1.1.1.1', 'req', ?)", (old_time,))
        self.assertEqual(self.store.q("SELECT COUNT(*) FROM ip_events WHERE at < ?", (time.time() - 86400,)).fetchone()[0], 1)

        self.store.ip_allow("2.2.2.2", "req", 100, 60)
        self.assertEqual(self.store.q("SELECT COUNT(*) FROM ip_events WHERE at < ?", (time.time() - 86400,)).fetchone()[0], 0)

    def test_v1_accounts_sync(self):
        """v1 register and result keep players and accounts tables identically in sync."""
        self.store = Store(self.db_path)
        reg_a = self.store.register({"playerId": "sync_a", "name": "SyncA"}, "127.0.0.1")
        reg_b = self.store.register({"playerId": "sync_b", "name": "SyncB"}, "127.0.0.1")
        tok_a = reg_a["token"]
        tok_b = reg_b["token"]

        # Check accounts rows created on register
        acc_a = self.store.q("SELECT * FROM accounts WHERE id='sync_a'").fetchone()
        acc_b = self.store.q("SELECT * FROM accounts WHERE id='sync_b'").fetchone()
        self.assertIsNotNone(acc_a)
        self.assertIsNotNone(acc_b)
        self.assertEqual(acc_a["name"], "SyncA")
        self.assertEqual(acc_b["name"], "SyncB")
        self.assertEqual(acc_a["rating"], START_RATING)

        self.store.put_dojo({
            "playerId": "sync_b",
            "token": tok_b,
            "dojo": {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]},
        })
        self.store.opponents({"playerId": "sync_a", "token": tok_a})

        # Run fight on v1
        self.store.result({"playerId": "sync_a", "token": tok_a, "defender": "sync_b", "win": True, "damage": 1000})

        # Verify players and accounts are completely identical
        for pid in ("sync_a", "sync_b"):
            p = self.store.q("SELECT * FROM players WHERE id=?", (pid,)).fetchone()
            a = self.store.q("SELECT * FROM accounts WHERE id=?", (pid,)).fetchone()
            self.assertEqual(p["dojo"], a["dojo"])
            for col in ("rating", "atk_fights", "atk_wins", "atk_damage", "def_fights", "def_wins", "def_damage_taken"):
                self.assertEqual(p[col], a[col], f"Mismatch for {pid} on column {col}")

    def test_v2_fight_start_and_daily_limit(self):
        """v2 fight start validation, snapshot hash, and 30 fights daily limit per UTC day."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "01" * 32})
            res_b = self.store.auth_device({"device": "02" * 32})
            tok_a = res_a["token"]

            acc_b = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()
            acc_a = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()
            did = acc_b["id"]
            aid = acc_a["id"]

            dojo_data = {
                "fighters": [
                    {"productid": "FIGH-1002", "characterInfo": {"cachedInfo": {"maxHp": 1365}}},
                ]
            }
            raw_dojo = json.dumps(dojo_data)
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (raw_dojo, did))

            # Defender cannot be self
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_start_v2({"defender": aid}, auth=f"Bearer {tok_a}")
            self.assertEqual(ctx.exception.status, 400)

            # Defender not found
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_start_v2({"defender": "nonexistent_id"}, auth=f"Bearer {tok_a}")
            self.assertEqual(ctx.exception.status, 404)

            # Defender banned
            self.store.q("UPDATE accounts SET status='banned' WHERE id=?", (did,))
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_start_v2({"defender": did}, auth=f"Bearer {tok_a}")
            self.assertEqual(ctx.exception.status, 403)
            self.store.q("UPDATE accounts SET status='ok' WHERE id=?", (did,))

            # Successful start
            start_res = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {tok_a}")
            self.assertIn("fight_id", start_res)
            self.assertEqual(start_res["defender"], did)
            self.assertEqual(start_res["player_no"], 2)
            self.assertEqual(start_res["snapshot_hash"], hashlib.sha256(raw_dojo.encode()).hexdigest())
            self.assertEqual(start_res["dojo"], dojo_data)

            # Reaching 30 started fights
            for _ in range(29):
                self.store.fight_start_v2({"defender": did}, auth=f"Bearer {tok_a}")

            # 31st fight start in same UTC day fails with 429
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_start_v2({"defender": did}, auth=f"Bearer {tok_a}")
            self.assertEqual(ctx.exception.status, 429)

            # Advance to next UTC day
            clock_t[0] += 86400.0
            next_day_start = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {tok_a}")
            self.assertIn("fight_id", next_day_start)

    def test_v2_fight_check_a(self):
        """Check a: fight exists, belongs to caller as attacker, and is not closed."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "11" * 32})
            self.store.auth_device({"device": "22" * 32})
            res_c = self.store.auth_device({"device": "33" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

            # Non-existent fight -> 404
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": 99999, "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 404)

            # Start fight by A
            fight = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            fid = fight["fight_id"]

            # Attacker C tries to end A's fight -> 403
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_c['token']}")
            self.assertEqual(ctx.exception.status, 403)

            clock_t[0] += 30.0
            # A ends fight successfully
            self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")

            # Ending already closed fight -> 409
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 409)

    def test_v2_fight_check_b(self):
        """Check b: damage > defender total HP results in 422 + flag 'impossible_damage', no fight changes committed."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "11" * 32})
            self.store.auth_device({"device": "22" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            aid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1500}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

            fight = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            fid = fight["fight_id"]

            clock_t[0] += 30.0
            # Negative damage -> 400
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": -10, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 400)

            # Non-int damage -> 400
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": "1500", "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 400)

            # Impossible damage > total HP -> 422
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 1501, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 422)

            # Check flags table has 'impossible_damage'
            flags = self.store.q("SELECT * FROM flags WHERE account_id=?", (aid,)).fetchall()
            self.assertEqual(len(flags), 1)
            self.assertEqual(flags[0]["kind"], "impossible_damage")
            detail = json.loads(flags[0]["detail"])
            self.assertEqual(detail["damage"], 1501)
            self.assertEqual(detail["total_hp"], 1500)

            # Verify fight row is NOT closed, unrated, no damage/duration saved
            f_row = self.store.q("SELECT * FROM fights WHERE id=?", (fid,)).fetchone()
            self.assertEqual(f_row["closed"], 0)
            self.assertEqual(f_row["rated"], 0)
            self.assertIsNone(f_row["damage"])

    def test_v2_fight_check_c(self):
        """Check c: win requires damage == total defender HP; else 422 + flag 'win_without_ko'."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "11" * 32})
            self.store.auth_device({"device": "22" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            aid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 2000}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

            fight = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            fid = fight["fight_id"]

            clock_t[0] += 30.0
            # Invalid win type -> 400
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": "yes", "damage": 2000, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 400)

            # Win of a 1-fighter team without enough damage for the KO (1999 < 2000) -> 422 + 'impossible_kos'
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 1999, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 422)

            flags = self.store.q("SELECT * FROM flags WHERE account_id=? AND kind='impossible_kos'", (aid,)).fetchall()
            self.assertEqual(len(flags), 1)

            # A win with fewer KOs than a majority -> 422 + 'win_without_ko'
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 0, "kos": 0, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 422)
            flags = self.store.q("SELECT * FROM flags WHERE account_id=? AND kind='win_without_ko'", (aid,)).fetchall()
            self.assertEqual(len(flags), 1)

            # Loss reported with damage < total_hp succeeds
            end_res = self.store.fight_end_v2({"fight_id": fid, "win": False, "damage": 500, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertIn("delta", end_res)
            f_row = self.store.q("SELECT * FROM fights WHERE id=?", (fid,)).fetchone()
            self.assertEqual(f_row["closed"], 1)

    def test_v2_fight_check_d_too_fast(self):
        """Check d: duration < MIN_ROUND_S * rounds -> 422 + flag 'too_fast'."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "11" * 32})
            self.store.auth_device({"device": "22" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            aid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            dojo = {
                "fighters": [
                    {"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}},
                    {"productid": "f2", "characterInfo": {"cachedInfo": {"maxHp": 1000}}},
                ]
            }
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

            fight = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            fid = fight["fight_id"]

            # 2 rounds need at least 24 seconds; advance only 23 seconds
            clock_t[0] += 23.0
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 2000, "rounds": 2}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 422)

            flags = self.store.q("SELECT * FROM flags WHERE account_id=? AND kind='too_fast'", (aid,)).fetchall()
            self.assertEqual(len(flags), 1)

    def test_v2_fight_best_of_three(self):
        """A 2-1 win (two KOs, third defender only damaged) is accepted, as in a real Dojo fight."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "33" * 32})
            self.store.auth_device({"device": "44" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            hps = [1365, 1263, 1727]
            dojo = {"fighters": [{"productid": "f%d" % i, "characterInfo": {"cachedInfo": {"maxHp": h}}} for i, h in enumerate(hps)]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))
            fight = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            clock_t[0] += 107.0
            out = self.store.fight_end_v2(
                {"fight_id": fight["fight_id"], "win": True, "damage": 1365 + 1212 + 1727, "kos": 2, "rounds": 3},
                auth=f"Bearer {res_a['token']}",
            )
            self.assertGreater(out["delta"], 0)

    def test_v2_fight_check_d_expired(self):
        """Check d: duration > 15 minutes -> fight expires, closed as loss for attacker, rated, returns 400."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "11" * 32})
            self.store.auth_device({"device": "22" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            aid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

            fight = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            fid = fight["fight_id"]

            # 15 minutes + 1 second = 901 seconds
            clock_t[0] += 901.0
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 400)
            self.assertIn("expired", ctx.exception.message)

            # Fight closed as loss for attacker and rated
            f_row = self.store.q("SELECT * FROM fights WHERE id=?", (fid,)).fetchone()
            self.assertEqual(f_row["closed"], 1)
            self.assertEqual(f_row["rated"], 1)
            self.assertEqual(f_row["winner"], did)

            # Attacker rating decreased, defender rating increased
            acc_a = self.store.q("SELECT rating FROM accounts WHERE id=?", (aid,)).fetchone()
            acc_d = self.store.q("SELECT rating FROM accounts WHERE id=?", (did,)).fetchone()
            self.assertLess(acc_a["rating"], START_RATING)
            self.assertGreater(acc_d["rating"], START_RATING)

            # Rating events exist
            events = self.store.q("SELECT * FROM rating_events WHERE fight_id=?", (fid,)).fetchall()
            self.assertEqual(len(events), 2)

    def test_v2_fight_check_e(self):
        """Check e: rounds must be an int between 1 and number of defender fighters."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "11" * 32})
            self.store.auth_device({"device": "22" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            aid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            # 2 defender fighters
            dojo = {
                "fighters": [
                    {"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}},
                    {"productid": "f2", "characterInfo": {"cachedInfo": {"maxHp": 1000}}},
                ]
            }
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

            fight = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            fid = fight["fight_id"]

            clock_t[0] += 50.0
            # rounds = 0 -> 400
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 2000, "rounds": 0}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 400)

            # rounds = 3 (greater than 2) -> 400
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 2000, "rounds": 3}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 400)

            # rounds is not int -> 400
            with self.assertRaises(ApiError) as ctx:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 2000, "rounds": "two"}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(ctx.exception.status, 400)

            # No flag written on bad rounds
            flags = self.store.q("SELECT * FROM flags WHERE account_id=?", (aid,)).fetchall()
            self.assertEqual(len(flags), 0)

    def test_v2_defender_daily_loss_cap(self):
        """Defender loses at most DEFENDER_DAILY_LOSS_CAP=100 per UTC day across fights."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "11" * 32})
            self.store.auth_device({"device": "22" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]

            # Give defender 2000 rating so no floor clamp
            self.store.q("UPDATE accounts SET rating=2000.0 WHERE id=?", (did,))
            self.store.q("UPDATE rating_events SET after=2000.0 WHERE player=? AND fight_id IS NULL", (did,))

            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

            # Attacker beats defender several times
            total_defender_loss = 0.0
            for i in range(10):
                f = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
                clock_t[0] += 30.0
                res = self.store.fight_end_v2({"fight_id": f["fight_id"], "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")
                total_defender_loss += res["delta"]

            # Defender rating cannot drop by more than 100 on this day
            d_rating = self.store.q("SELECT rating FROM accounts WHERE id=?", (did,)).fetchone()["rating"]
            self.assertAlmostEqual(d_rating, 1900.0, places=4)

            # Rating events contain 'defender_cap'
            cap_events = self.store.q("SELECT * FROM rating_events WHERE player=? AND reason_codes LIKE '%defender_cap%'", (did,)).fetchall()
            self.assertGreater(len(cap_events), 0)

            # Attacker's last win yielded 0 delta
            f_extra = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            clock_t[0] += 30.0
            res_extra = self.store.fight_end_v2({"fight_id": f_extra["fight_id"], "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(res_extra["delta"], 0)

            # Next UTC day, cap resets
            clock_t[0] += 86400.0
            f_next = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            clock_t[0] += 30.0
            res_next = self.store.fight_end_v2({"fight_id": f_next["fight_id"], "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            self.assertGreater(res_next["delta"], 0)

    def test_v2_idempotency_retry_and_purge(self):
        """Repeating idem key returns stored response unchanged; rows >24h are purged."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "11" * 32})
            self.store.auth_device({"device": "22" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            aid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

            # Pre-seed an expired idempotency row (>24h old)
            self.store.q(
                "INSERT INTO idempotency (account_id, key, response, at) VALUES (?, 'old_key', '{}', ?)",
                (aid, clock_t[0] - 90000.0),
            )
            self.assertEqual(self.store.q("SELECT COUNT(*) FROM idempotency").fetchone()[0], 1)

            fight = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            fid = fight["fight_id"]

            clock_t[0] += 30.0
            resp1 = self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 1000, "rounds": 1, "idem": "idem-123"}, auth=f"Bearer {res_a['token']}")

            # Old key is purged
            self.assertIsNone(self.store.q("SELECT * FROM idempotency WHERE key='old_key'").fetchone())

            # Repeating with same idem key returns exact same response without re-rating or 409 error
            resp2 = self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 1000, "rounds": 1, "idem": "idem-123"}, auth=f"Bearer {res_a['token']}")
            self.assertEqual(resp1, resp2)

            # Rating events count for attacker in this fight is exactly 1 (not duplicated)
            evs = self.store.q("SELECT * FROM rating_events WHERE player=? AND fight_id=?", (aid, fid)).fetchall()
            self.assertEqual(len(evs), 1)

    def test_v2_win_rate_statistical_flag(self):
        """Account with >=50 v2 fights and >90% win rate gets flag 'win_rate' once, unreviewed, no ban."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "11" * 32})
            self.store.auth_device({"device": "22" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            aid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

            # Pre-seed 49 v2 fights directly in DB: 45 wins, 4 losses (45/49 = 91.8%) from previous days
            past_time = clock_t[0] - 86400 * 3
            for i in range(49):
                is_win = i < 45
                self.store.q(
                    """
                    INSERT INTO fights (mode, attacker, defender, started, ended, winner, rounds_a, rounds_d, rated, status, snapshot_hash, damage, duration_s, closed)
                    VALUES ('dojo', ?, ?, ?, ?, ?, ?, ?, 1, 'ok', 'dummy_hash', 1000, 30.0, 1)
                    """,
                    (aid, did, past_time, past_time, aid if is_win else did, 1 if is_win else 0, 0 if is_win else 1),
                )

            # No flag yet before 50th fight
            self.assertEqual(self.store.q("SELECT COUNT(*) FROM flags WHERE account_id=?", (aid,)).fetchone()[0], 0)

            # 50th fight via API (a win: 46 / 50 = 92% > 90%)
            f50 = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            clock_t[0] += 30.0
            self.store.fight_end_v2({"fight_id": f50["fight_id"], "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")

            # Flag 'win_rate' is added once, unreviewed
            flags = self.store.q("SELECT * FROM flags WHERE account_id=? AND kind='win_rate'", (aid,)).fetchall()
            self.assertEqual(len(flags), 1)
            self.assertEqual(flags[0]["reviewed"], 0)

            # Flags never ban automatically
            acc = self.store.q("SELECT status FROM accounts WHERE id=?", (aid,)).fetchone()
            self.assertEqual(acc["status"], "ok")

            # 51st fight win does not duplicate the flag
            f51 = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            clock_t[0] += 30.0
            self.store.fight_end_v2({"fight_id": f51["fight_id"], "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")

            flags2 = self.store.q("SELECT * FROM flags WHERE account_id=? AND kind='win_rate'", (aid,)).fetchall()
            self.assertEqual(len(flags2), 1)

    def test_v2_leaderboard_hiding(self):
        """v2 leaderboard hides accounts that are banned or have unreviewed flags."""
        self.store = Store(self.db_path)
        # Create 4 accounts from distinct IPs to stay within registration limits
        self.store.auth_device({"device": "01" * 32}, ip="10.0.0.1")
        self.store.auth_device({"device": "02" * 32}, ip="10.0.0.2")
        self.store.auth_device({"device": "03" * 32}, ip="10.0.0.3")
        self.store.auth_device({"device": "04" * 32}, ip="10.0.0.4")

        a1 = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
        a2 = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
        a3 = self.store.q("SELECT id FROM accounts WHERE player_no=3").fetchone()["id"]
        a4 = self.store.q("SELECT id FROM accounts WHERE player_no=4").fetchone()["id"]

        self.store.q("UPDATE accounts SET name='PlayerOK', rating=1100 WHERE id=?", (a1,))
        self.store.q("UPDATE accounts SET name='PlayerBanned', status='banned', rating=1200 WHERE id=?", (a2,))
        self.store.q("UPDATE accounts SET name='PlayerFlagged', rating=1300 WHERE id=?", (a3,))
        self.store.q("UPDATE accounts SET name='PlayerReviewed', rating=1400 WHERE id=?", (a4,))

        # Flag for a3 (unreviewed)
        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, 'impossible_damage', '{}', 100, 0)", (a3,))
        # Flag for a4 (reviewed)
        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, 'impossible_damage', '{}', 100, 1)", (a4,))

        lb = self.store.leaderboard_v2({"statName": "Rating"})
        entries = lb["Leaderboard"]
        pids = [e["PlayFabId"] for e in entries]

        # a1 and a4 should be present
        self.assertIn(a1, pids)
        self.assertIn(a4, pids)

        # a2 (banned) and a3 (unreviewed flag) must be HIDDEN
        self.assertNotIn(a2, pids)
        self.assertNotIn(a3, pids)

    def test_v2_http_routes_fights(self):
        """HTTP endpoints POST /v2/fight/start, /v2/fight/end, and /v2/leaderboard function over wire."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        handler_cls = make_handler(self.store, False)
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler_cls)
        port = server.server_address[1]
        t = threading.Thread(target=server.serve_forever, daemon=True)
        t.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            # Create user A and B
            body_a = json.dumps({"device": "61" * 32}).encode()
            conn.request("POST", "/v2/auth/device", body_a, {"Content-Type": "application/json"})
            tok_a = json.loads(conn.getresponse().read().decode())["token"]

            body_b = json.dumps({"device": "62" * 32}).encode()
            conn.request("POST", "/v2/auth/device", body_b, {"Content-Type": "application/json"})
            tok_b = json.loads(conn.getresponse().read().decode())["token"]

            b_id = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), b_id))

            # 1. POST /v2/fight/start
            start_body = json.dumps({"defender": b_id}).encode()
            conn.request("POST", "/v2/fight/start", start_body, {"Content-Type": "application/json", "Authorization": f"Bearer {tok_a}"})
            resp_start = conn.getresponse()
            self.assertEqual(resp_start.status, 200)
            fight_data = json.loads(resp_start.read().decode())
            fid = fight_data["fight_id"]

            # Fast forward fight start by updating DB
            self.store.q("UPDATE fights SET started=? WHERE id=?", (time.time() - 30.0, fid))

            # 2. POST /v2/fight/end
            end_body = json.dumps({"fight_id": fid, "win": True, "damage": 1000, "rounds": 1}).encode()
            conn.request("POST", "/v2/fight/end", end_body, {"Content-Type": "application/json", "Authorization": f"Bearer {tok_a}"})
            resp_end = conn.getresponse()
            self.assertEqual(resp_end.status, 200)
            end_data = json.loads(resp_end.read().decode())
            self.assertIn("delta", end_data)

            # 3. POST /v2/leaderboard
            lb_body = json.dumps({"statName": "Rating"}).encode()
            conn.request("POST", "/v2/leaderboard", lb_body, {"Content-Type": "application/json", "Authorization": f"Bearer {tok_a}"})
            resp_lb = conn.getresponse()
            self.assertEqual(resp_lb.status, 200)
            lb_data = json.loads(resp_lb.read().decode())
            self.assertIn("Leaderboard", lb_data)
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_v2_refused_impossible_damage_keeps_flag_via_run_action(self):
        """A refused impossible_damage request keeps its flag in DB via run_action but changes nothing else."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        handler_cls = make_handler(self.store, False)
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler_cls)
        port = server.server_address[1]
        t = threading.Thread(target=server.serve_forever, daemon=True)
        t.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            # Create user A and B
            body_a = json.dumps({"device": "71" * 32}).encode()
            conn.request("POST", "/v2/auth/device", body_a, {"Content-Type": "application/json"})
            tok_a = json.loads(conn.getresponse().read().decode())["token"]

            body_b = json.dumps({"device": "72" * 32}).encode()
            conn.request("POST", "/v2/auth/device", body_b, {"Content-Type": "application/json"})
            tok_b = json.loads(conn.getresponse().read().decode())["token"]

            b_id = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            a_id = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1200}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), b_id))

            # Start fight
            start_body = json.dumps({"defender": b_id}).encode()
            conn.request("POST", "/v2/fight/start", start_body, {"Content-Type": "application/json", "Authorization": f"Bearer {tok_a}"})
            resp_start = conn.getresponse()
            fid = json.loads(resp_start.read().decode())["fight_id"]

            # Fast forward fight start
            self.store.q("UPDATE fights SET started=? WHERE id=?", (time.time() - 30.0, fid))

            # End fight with impossible damage (1201 > 1200)
            end_body = json.dumps({"fight_id": fid, "win": True, "damage": 1201, "rounds": 1}).encode()
            conn.request("POST", "/v2/fight/end", end_body, {"Content-Type": "application/json", "Authorization": f"Bearer {tok_a}", "Connection": "close"})
            resp_end = conn.getresponse()
            self.assertEqual(resp_end.status, 422)

            # 1. Flag kept in DB
            flags = self.store.q("SELECT * FROM flags WHERE account_id=?", (a_id,)).fetchall()
            self.assertEqual(len(flags), 1)
            self.assertEqual(flags[0]["kind"], "impossible_damage")
            detail = json.loads(flags[0]["detail"])
            self.assertEqual(detail["damage"], 1201)
            self.assertEqual(detail["total_hp"], 1200)

            # 2. Fight remains open, unrated, no damage or duration stored
            f_row = self.store.q("SELECT * FROM fights WHERE id=?", (fid,)).fetchone()
            self.assertEqual(f_row["closed"], 0)
            self.assertEqual(f_row["rated"], 0)
            self.assertIsNone(f_row["damage"])
            self.assertIsNone(f_row["duration_s"])

            # 3. Account ratings and stats are untouched
            acc_a = self.store.q("SELECT * FROM accounts WHERE id=?", (a_id,)).fetchone()
            acc_b = self.store.q("SELECT * FROM accounts WHERE id=?", (b_id,)).fetchone()
            self.assertEqual(acc_a["rating"], START_RATING)
            self.assertEqual(acc_b["rating"], START_RATING)
            self.assertEqual(acc_a["atk_fights"], 0)
            self.assertEqual(acc_b["def_fights"], 0)

            # 4. No rating_events rows for this fight
            self.assertEqual(self.store.q("SELECT COUNT(*) FROM rating_events WHERE fight_id=?", (fid,)).fetchone()[0], 0)
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_v2_unreported_fight_expires_on_next_action(self):
        """Unreported open fights older than 15m expire as a rated loss on next fight_start or fight_end."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "81" * 32})
            self.store.auth_device({"device": "82" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            aid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

            # Start fight 1 at t=0
            f1 = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            f1_id = f1["fight_id"]

            # Attacker quits/abandons fight 1. Advance time past 15 minutes (901 seconds)
            clock_t[0] += 901.0

            # Attacker starts fight 2. This must close fight 1 as a rated loss!
            f2 = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            f2_id = f2["fight_id"]
            self.assertNotEqual(f1_id, f2_id)

            # Verify fight 1 is closed, status='expired', winner=did, rated=1
            f1_row = self.store.q("SELECT * FROM fights WHERE id=?", (f1_id,)).fetchone()
            self.assertEqual(f1_row["closed"], 1)
            self.assertEqual(f1_row["status"], "expired")
            self.assertEqual(f1_row["winner"], did)
            self.assertEqual(f1_row["rated"], 1)

            # Rating updated: attacker lost rating, defender gained
            acc_a = self.store.q("SELECT rating FROM accounts WHERE id=?", (aid,)).fetchone()
            acc_d = self.store.q("SELECT rating FROM accounts WHERE id=?", (did,)).fetchone()
            self.assertLess(acc_a["rating"], START_RATING)
            self.assertGreater(acc_d["rating"], START_RATING)

            # Next test: abandoned fight expires when fight_end_v2 is called on another fight
            # Start fight 3 at current time
            f3 = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            f3_id = f3["fight_id"]
            # f2 was left open! Simulate f2 becoming older than 15 mins
            self.store.q("UPDATE fights SET started=? WHERE id=?", (clock_t[0] - 1000.0, f2_id))
            # Calling fight_end_v2 on f3 will expire f2!
            clock_t[0] += 30.0
            self.store.fight_end_v2({"fight_id": f3_id, "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")
            f2_row = self.store.q("SELECT * FROM fights WHERE id=?", (f2_id,)).fetchone()
            self.assertEqual(f2_row["closed"], 1)
            self.assertEqual(f2_row["status"], "expired")

    def test_v2_daily_starts_ignores_v1_fights(self):
        """The 30 starts per day limit counts only v2 fights (snapshot_hash IS NOT NULL), not v1 fights."""
        from unittest.mock import patch
        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_a = self.store.auth_device({"device": "91" * 32})
            self.store.auth_device({"device": "92" * 32})
            did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            aid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

            # Simulate 30 v1 fights started today (snapshot_hash IS NULL)
            for _ in range(30):
                self.store.q(
                    """
                    INSERT INTO fights (mode, attacker, defender, started, ended, winner, rounds_a, rounds_d, rated, status, snapshot_hash, closed)
                    VALUES ('dojo', ?, ?, ?, ?, ?, 1, 0, 1, 'ok', NULL, 0)
                    """,
                    (aid, did, clock_t[0], clock_t[0], aid),
                )

            # v2 fight start must SUCCEED because v1 fights do not count toward v2 daily limit
            f_v2 = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {res_a['token']}")
            self.assertIn("fight_id", f_v2)

    def test_v2_bearer_auth_only_from_authorization_header(self):
        """Bearer auth must come only from Authorization header; token in body is ignored/rejected."""
        self.store = Store(self.db_path)
        res_a = self.store.auth_device({"device": "a1" * 32})
        self.store.auth_device({"device": "a2" * 32})
        did = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
        tok = res_a["token"]
        dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
        self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), did))

        # 1. fight_start_v2 with token in body only fails with 401
        with self.assertRaises(ApiError) as ctx:
            self.store.fight_start_v2({"defender": did, "token": tok})
        self.assertEqual(ctx.exception.status, 401)

        # 2. fight_start_v2 with auth header succeeds
        f = self.store.fight_start_v2({"defender": did}, auth=f"Bearer {tok}")
        fid = f["fight_id"]

        # 3. fight_end_v2 with token in body only fails with 401
        with self.assertRaises(ApiError) as ctx:
            self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 1000, "rounds": 1, "token": tok})
        self.assertEqual(ctx.exception.status, 401)

        # 4. leaderboard_v2 with around=True and token in body only fails with 401
        with self.assertRaises(ApiError) as ctx:
            self.store.leaderboard_v2({"around": True, "token": tok})
        self.assertEqual(ctx.exception.status, 401)

    def test_rate_limit_121_failing_requests_get_429(self):
        """121 failing requests from one IP within a minute get a 429 on the last one."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        handler_cls = make_handler(self.store, False)
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler_cls)
        port = server.server_address[1]
        t = threading.Thread(target=server.serve_forever, daemon=True)
        t.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            fail_post_body = json.dumps({"playerId": "nonexistent", "token": "bad"}).encode()
            for i in range(120):
                if i % 2 == 0:
                    conn.request("POST", "/v1/opponents", fail_post_body, {"Content-Type": "application/json"})
                    resp = conn.getresponse()
                    self.assertEqual(resp.status, 401)
                    resp.read()
                else:
                    conn.request("GET", "/v2/me", headers={"Authorization": "Bearer badtoken"})
                    resp = conn.getresponse()
                    self.assertEqual(resp.status, 401)
                    resp.read()

            # 121st request must receive 429
            conn.request("GET", "/v2/me", headers={"Authorization": "Bearer badtoken"})
            resp_last = conn.getresponse()
            self.assertEqual(resp_last.status, 429)
            data = json.loads(resp_last.read().decode())
            self.assertEqual(data.get("error"), "slow down")
        finally:
            conn.close()
            server.shutdown()
            server.server_close()


    def test_rate_limit_failing_requests_within_minute(self):
        """121 failing requests from one IP within a minute get a 429 on the last one."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        handler_cls = make_handler(self.store, False)
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler_cls)
        port = server.server_address[1]
        t = threading.Thread(target=server.serve_forever, daemon=True)
        t.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            # Send 120 failing requests (60 POSTs and 60 GETs to verify both methods)
            for i in range(60):
                # Failing POST: invalid json or missing fields raising ApiError(400)
                body = json.dumps({"playerId": "invalid playerId with spaces!!"}).encode()
                conn.request("POST", "/v1/register", body, {"Content-Type": "application/json"})
                resp = conn.getresponse()
                self.assertEqual(resp.status, 400)
                resp.read()

            for i in range(60):
                # Failing GET: GET /v2/me without Authorization header raising ApiError(401)
                conn.request("GET", "/v2/me")
                resp = conn.getresponse()
                self.assertEqual(resp.status, 401)
                resp.read()

            # The 121st request from the same IP within the minute must get 429
            conn.request("GET", "/v2/me")
            resp121 = conn.getresponse()
            self.assertEqual(resp121.status, 429)
            data121 = json.loads(resp121.read().decode())
            self.assertEqual(data121.get("error"), "slow down")
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_admin_localhost_check_non_local_peer_gets_404(self):
        """Non-local peer gets 404 on /admin and /admin/api/*; X-Forwarded-For cannot spoof it even with trust_proxy."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)

        # 1. Server simulating a non-local TCP peer address (192.168.1.100)
        base_handler = make_handler(self.store, True)

        class NonLocalHandler(base_handler):
            def setup(self):
                super().setup()
                self.client_address = ("192.168.1.100", 54321)

        server_non_local = ThreadingHTTPServer(("127.0.0.1", 0), NonLocalHandler)
        port_non_local = server_non_local.server_address[1]
        t1 = threading.Thread(target=server_non_local.serve_forever, daemon=True)
        t1.start()

        # 2. Server with real localhost TCP peer address
        server_local = ThreadingHTTPServer(("127.0.0.1", 0), base_handler)
        port_local = server_local.server_address[1]
        t2 = threading.Thread(target=server_local.serve_forever, daemon=True)
        t2.start()

        try:
            # Test non-local peer attempting to access admin routes with spoofed X-Forwarded-For: 127.0.0.1
            conn_nl = HTTPConnection("127.0.0.1", port_non_local)
            spoof_headers = {"X-Forwarded-For": "127.0.0.1", "CF-Connecting-IP": "127.0.0.1"}

            # GET /admin
            conn_nl.request("GET", "/admin", headers=spoof_headers)
            resp = conn_nl.getresponse()
            self.assertEqual(resp.status, 404)
            resp.read()

            # GET /admin/api/flags
            conn_nl.request("GET", "/admin/api/flags", headers=spoof_headers)
            resp = conn_nl.getresponse()
            self.assertEqual(resp.status, 404)
            resp.read()

            # POST /admin/api/ban
            ban_body = json.dumps({"account_id": "test"}).encode()
            post_headers = dict(spoof_headers)
            post_headers.update({"X-Admin": "1", "Content-Type": "application/json"})
            conn_nl.request("POST", "/admin/api/ban", ban_body, headers=post_headers)
            resp = conn_nl.getresponse()
            self.assertEqual(resp.status, 404)
            resp.read()

            conn_nl.close()

            # Test genuine local peer: accessing /admin and /admin/api/flags succeeds
            conn_loc = HTTPConnection("127.0.0.1", port_local)
            conn_loc.request("GET", "/admin")
            resp_loc_html = conn_loc.getresponse()
            self.assertEqual(resp_loc_html.status, 200)
            self.assertIn("text/html", resp_loc_html.headers.get("Content-Type", ""))
            resp_loc_html.read()

            conn_loc.request("GET", "/admin/api/flags")
            resp_loc_api = conn_loc.getresponse()
            self.assertEqual(resp_loc_api.status, 200)
            self.assertIn("application/json", resp_loc_api.headers.get("Content-Type", ""))
            resp_loc_api.read()

            conn_loc.close()
        finally:
            server_non_local.shutdown()
            server_non_local.server_close()
            server_local.shutdown()
            server_local.server_close()

    def test_admin_proxy_headers_return_404_from_localhost(self):
        """Tunneled internet requests with proxy headers arriving from localhost get 404 on all /admin routes."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        # Direct unit test of is_admin_allowed helper
        class DummyHandler:
            def __init__(self, ip, headers_dict):
                self.client_address = (ip, 12345)
                self.headers = headers_dict

        self.assertTrue(is_admin_allowed(DummyHandler("127.0.0.1", {})))
        self.assertTrue(is_admin_allowed(DummyHandler("::1", {})))
        self.assertFalse(is_admin_allowed(DummyHandler("192.168.1.1", {})))

        for header_name in ADMIN_PROXY_HEADERS:
            self.assertFalse(
                is_admin_allowed(DummyHandler("127.0.0.1", {header_name: "dummy"})),
                f"is_admin_allowed should reject {header_name}"
            )
            self.assertFalse(
                is_admin_allowed(DummyHandler("::1", {header_name: "dummy"})),
                f"is_admin_allowed should reject ::1 with {header_name}"
            )

        # HTTP integration test over real socket
        self.store = Store(self.db_path)
        self.store.register({"playerId": "target_acc", "name": "Target"}, "127.0.0.1")

        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, True))
        port = server.server_address[1]
        t = threading.Thread(target=server.serve_forever, daemon=True)
        t.start()

        expected_headers = [
            "X-Forwarded-For",
            "X-Real-IP",
            "Forwarded",
            "CF-Connecting-IP",
            "CF-Ray",
            "CF-IPCountry",
        ]
        self.assertEqual(set(ADMIN_PROXY_HEADERS), set(expected_headers))

        try:
            conn = HTTPConnection("127.0.0.1", port)

            # Test each proxy header returns 404 for GET /admin, GET /admin/api/flags, and POST /admin/api/ban
            for h in expected_headers:
                proxy_val = "198.51.100.1" if "IP" in h or "For" in h else "test-proxy-token"

                # 1. GET /admin
                conn.request("GET", "/admin", headers={h: proxy_val})
                resp = conn.getresponse()
                self.assertEqual(resp.status, 404, f"GET /admin must return 404 when {h} is present")
                resp.read()

                # 2. GET /admin/api/flags
                conn.request("GET", "/admin/api/flags", headers={h: proxy_val})
                resp = conn.getresponse()
                self.assertEqual(resp.status, 404, f"GET /admin/api/flags must return 404 when {h} is present")
                resp.read()

                # 3. POST /admin/api/ban
                ban_payload = json.dumps({"account_id": "target_acc"}).encode()
                conn.request(
                    "POST",
                    "/admin/api/ban",
                    ban_payload,
                    headers={
                        h: proxy_val,
                        "X-Admin": "1",
                        "Content-Type": "application/json",
                    },
                )
                resp = conn.getresponse()
                self.assertEqual(resp.status, 404, f"POST /admin/api/ban must return 404 when {h} is present")
                resp.read()

                # 4. POST /admin/api/fight/void
                void_payload = json.dumps({"fight_id": 9999}).encode()
                conn.request(
                    "POST",
                    "/admin/api/fight/void",
                    void_payload,
                    headers={
                        h: proxy_val,
                        "X-Admin": "1",
                        "Content-Type": "application/json",
                    },
                )
                resp = conn.getresponse()
                self.assertEqual(resp.status, 404, f"POST /admin/api/fight/void must return 404 when {h} is present")
                resp.read()

            # Baseline check: genuine localhost without proxy headers gets 200
            conn.request("GET", "/admin")
            resp_ok = conn.getresponse()
            self.assertEqual(resp_ok.status, 200)
            resp_ok.read()

            conn.request("GET", "/admin/api/flags")
            resp_ok = conn.getresponse()
            self.assertEqual(resp_ok.status, 200)
            resp_ok.read()

            conn.close()
        finally:
            server.shutdown()
            server.server_close()

    def test_admin_missing_x_admin_header_gets_403(self):
        """Admin POSTs without X-Admin: 1 get 403."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = server.server_address[1]
        t = threading.Thread(target=server.serve_forever, daemon=True)
        t.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            body = json.dumps({"account_id": "test"}).encode()

            # 1. Missing X-Admin header
            conn.request("POST", "/admin/api/ban", body, {"Content-Type": "application/json"})
            resp = conn.getresponse()
            self.assertEqual(resp.status, 403)
            resp.read()

            # 2. Wrong value X-Admin: 0
            conn.request("POST", "/admin/api/ban", body, {"Content-Type": "application/json", "X-Admin": "0"})
            resp = conn.getresponse()
            self.assertEqual(resp.status, 403)
            resp.read()

            # 3. POST /admin/api/flag/review missing X-Admin
            review_body = json.dumps({"flag_id": 1}).encode()
            conn.request("POST", "/admin/api/flag/review", review_body, {"Content-Type": "application/json"})
            resp = conn.getresponse()
            self.assertEqual(resp.status, 403)
            resp.read()

            # 4. POST /admin/api/fight/void missing X-Admin
            void_body = json.dumps({"fight_id": 1}).encode()
            conn.request("POST", "/admin/api/fight/void", void_body, {"Content-Type": "application/json"})
            resp = conn.getresponse()
            self.assertEqual(resp.status, 403)
            resp.read()

            # 5. With X-Admin: 1, CSRF check passes (returns 404 for unknown account, NOT 403)
            conn.request("POST", "/admin/api/ban", body, {"Content-Type": "application/json", "X-Admin": "1"})
            resp = conn.getresponse()
            self.assertEqual(resp.status, 404)
            resp.read()
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_admin_review_flag(self):
        """Admin can list flags (unreviewed first) and review a flag via POST /admin/api/flag/review."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        # Create an account
        res_a = self.store.auth_device({"device": "e1" * 32, "name": "CheaterTarget"})
        acc_id = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]

        # Insert two flags: one reviewed, one unreviewed
        t = time.time()
        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, 'speed', 'fast', ?, 1)", (acc_id, t - 100))
        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, 'impossible_damage', '{\"hp\":100}', ?, 0)", (acc_id, t - 50))
        self.store.db.commit()

        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = server.server_address[1]
        t_srv = threading.Thread(target=server.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)

            # GET /admin/api/flags: unreviewed first
            conn.request("GET", "/admin/api/flags")
            resp = conn.getresponse()
            self.assertEqual(resp.status, 200)
            data = json.loads(resp.read().decode())
            flags = data["flags"]
            self.assertEqual(len(flags), 2)
            self.assertFalse(flags[0]["reviewed"])
            self.assertEqual(flags[0]["kind"], "impossible_damage")
            self.assertEqual(flags[0]["name"], "CheaterTarget")
            self.assertEqual(flags[0]["account_id"], acc_id)
            self.assertEqual(flags[0]["player_no"], 1)
            self.assertTrue(flags[1]["reviewed"])

            unreviewed_id = flags[0]["id"]

            # POST /admin/api/flag/review
            review_body = json.dumps({"flag_id": unreviewed_id}).encode()
            conn.request("POST", "/admin/api/flag/review", review_body, {"Content-Type": "application/json", "X-Admin": "1"})
            resp_rev = conn.getresponse()
            self.assertEqual(resp_rev.status, 200)
            rev_data = json.loads(resp_rev.read().decode())
            self.assertTrue(rev_data.get("ok"))

            # Verify in DB
            flag_row = self.store.q("SELECT reviewed FROM flags WHERE id=?", (unreviewed_id,)).fetchone()
            self.assertEqual(flag_row["reviewed"], 1)
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_admin_ban_unban_sync(self):
        """Ban and unban update accounts.status AND players.banned in sync."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        res_a = self.store.auth_device({"device": "e2" * 32, "name": "BannablePlayer"})
        acc_id = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
        tok = res_a["token"]

        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = server.server_address[1]
        t_srv = threading.Thread(target=server.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)

            # Initially ok
            conn.request("GET", "/v2/me", headers={"Authorization": f"Bearer {tok}"})
            r_ok = conn.getresponse()
            self.assertEqual(r_ok.status, 200)
            r_ok.read()

            # 1. Ban account
            ban_body = json.dumps({"account_id": acc_id, "reason_code": "abuse", "length": "permanent", "reason_text": "testing ban"}).encode()
            conn.request("POST", "/admin/api/ban", ban_body, {"Content-Type": "application/json", "X-Admin": "1"})
            resp_ban = conn.getresponse()
            self.assertEqual(resp_ban.status, 200)
            self.assertEqual(json.loads(resp_ban.read().decode())["status"], "banned")

            # Check accounts and players tables
            acc = self.store.q("SELECT status FROM accounts WHERE id=?", (acc_id,)).fetchone()
            ply = self.store.q("SELECT banned FROM players WHERE id=?", (acc_id,)).fetchone()
            self.assertEqual(acc["status"], "banned")
            self.assertEqual(ply["banned"], 1)

            # Request to /v2/me gets 403
            conn.request("GET", "/v2/me", headers={"Authorization": f"Bearer {tok}"})
            r_403 = conn.getresponse()
            self.assertEqual(r_403.status, 403)
            r_403.read()

            # 2. Unban account
            unban_body = json.dumps({"account_id": acc_id, "reason": "testing unban"}).encode()
            conn.request("POST", "/admin/api/unban", unban_body, {"Content-Type": "application/json", "X-Admin": "1"})
            resp_unban = conn.getresponse()
            self.assertEqual(resp_unban.status, 200)
            self.assertEqual(json.loads(resp_unban.read().decode())["status"], "ok")

            acc2 = self.store.q("SELECT status FROM accounts WHERE id=?", (acc_id,)).fetchone()
            ply2 = self.store.q("SELECT banned FROM players WHERE id=?", (acc_id,)).fetchone()
            self.assertEqual(acc2["status"], "ok")
            self.assertEqual(ply2["banned"], 0)

            # Request to /v2/me succeeds again
            conn.request("GET", "/v2/me", headers={"Authorization": f"Bearer {tok}"})
            r_ok2 = conn.getresponse()
            self.assertEqual(r_ok2.status, 200)
            r_ok2.read()
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_admin_void_and_double_void(self):
        """Voiding a fight reverses rating change, creates rating_event, keeps SUM(after-before)==rating, and double void returns 409."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        # Register two accounts and run a fight
        res_a = self.store.auth_device({"device": "f1" * 32, "name": "FighterA"})
        res_b = self.store.auth_device({"device": "f2" * 32, "name": "FighterB"})
        aid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
        bid = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]

        dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
        self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), bid))

        # Start fight
        f = self.store.fight_start_v2({"defender": bid}, auth=f"Bearer {res_a['token']}")
        fid = f["fight_id"]
        self.store.q("UPDATE fights SET started=? WHERE id=?", (time.time() - 30.0, fid))

        # End fight with A winning
        self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")

        # Ratings changed
        acc_a_pre = self.store.q("SELECT rating FROM accounts WHERE id=?", (aid,)).fetchone()["rating"]
        acc_b_pre = self.store.q("SELECT rating FROM accounts WHERE id=?", (bid,)).fetchone()["rating"]
        self.assertGreater(acc_a_pre, START_RATING)
        self.assertLess(acc_b_pre, START_RATING)

        # SUM(after - before) == rating holds
        sum_a = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (aid,)).fetchone()[0]
        sum_b = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (bid,)).fetchone()[0]
        self.assertAlmostEqual(acc_a_pre, sum_a, places=6)
        self.assertAlmostEqual(acc_b_pre, sum_b, places=6)

        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = server.server_address[1]
        t_srv = threading.Thread(target=server.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)

            # 1. Void fight
            void_body = json.dumps({"fight_id": fid}).encode()
            conn.request("POST", "/admin/api/fight/void", void_body, {"Content-Type": "application/json", "X-Admin": "1"})
            resp_void = conn.getresponse()
            self.assertEqual(resp_void.status, 200)
            data_void = json.loads(resp_void.read().decode())
            self.assertEqual(data_void.get("status"), "voided")

            # Check fights table: status = 'voided'
            f_row = self.store.q("SELECT status FROM fights WHERE id=?", (fid,)).fetchone()
            self.assertEqual(f_row["status"], "voided")

            # Ratings reverted back to baseline (START_RATING) in both accounts and players
            acc_a_post = self.store.q("SELECT rating FROM accounts WHERE id=?", (aid,)).fetchone()["rating"]
            acc_b_post = self.store.q("SELECT rating FROM accounts WHERE id=?", (bid,)).fetchone()["rating"]
            ply_a_post = self.store.q("SELECT rating FROM players WHERE id=?", (aid,)).fetchone()["rating"]
            ply_b_post = self.store.q("SELECT rating FROM players WHERE id=?", (bid,)).fetchone()["rating"]

            self.assertAlmostEqual(acc_a_post, START_RATING, places=6)
            self.assertAlmostEqual(acc_b_post, START_RATING, places=6)
            self.assertAlmostEqual(ply_a_post, START_RATING, places=6)
            self.assertAlmostEqual(ply_b_post, START_RATING, places=6)

            # Check rating_events has reversal rows with reason_codes = ["voided"]
            rev_a = self.store.q("SELECT * FROM rating_events WHERE player=? ORDER BY id DESC LIMIT 1", (aid,)).fetchone()
            rev_b = self.store.q("SELECT * FROM rating_events WHERE player=? ORDER BY id DESC LIMIT 1", (bid,)).fetchone()
            self.assertEqual(json.loads(rev_a["reason_codes"]), ["voided"])
            self.assertEqual(json.loads(rev_b["reason_codes"]), ["voided"])
            self.assertEqual(rev_a["fight_id"], fid)
            self.assertEqual(rev_b["fight_id"], fid)
            self.assertAlmostEqual(rev_a["before"], acc_a_pre, places=6)
            self.assertAlmostEqual(rev_a["after"], START_RATING, places=6)
            self.assertAlmostEqual(rev_b["before"], acc_b_pre, places=6)
            self.assertAlmostEqual(rev_b["after"], START_RATING, places=6)

            # Check SUM(after - before) == rating holds after voiding!
            sum_a_post = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (aid,)).fetchone()[0]
            sum_b_post = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (bid,)).fetchone()[0]
            self.assertAlmostEqual(acc_a_post, sum_a_post, places=6)
            self.assertAlmostEqual(acc_b_post, sum_b_post, places=6)

            # 2. Voiding a second time must return 409 Conflict
            conn.request("POST", "/admin/api/fight/void", void_body, {"Content-Type": "application/json", "X-Admin": "1"})
            resp_void2 = conn.getresponse()
            self.assertEqual(resp_void2.status, 409)
            resp_void2.read()

            # Ratings and sum untouched
            sum_a_final = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (aid,)).fetchone()[0]
            self.assertAlmostEqual(sum_a_final, START_RATING, places=6)
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_admin_account_endpoint_and_html_page(self):
        """GET /admin returns self-contained HTML page; GET /admin/api/account returns account without recovery_hash, last 50 fights, flags, and no IPs."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        res = self.store.auth_device({"device": "a1" * 32, "name": "PlayerAccount"})
        acc = self.store.q("SELECT * FROM accounts WHERE player_no=1").fetchone()
        aid = acc["id"]
        rec_code = res["recovery_code"]

        # Insert a fight and a flag
        t = time.time()
        self.store.q(
            """
            INSERT INTO fights (attacker, defender, started, ended, winner, rounds_a, rounds_d, rated, status)
            VALUES (?, 'other_player', ?, ?, ?, 1, 0, 1, 'ok')
            """,
            (aid, t - 60, t - 30, aid),
        )
        fid = self.store.q("SELECT id FROM fights WHERE attacker=?", (aid,)).fetchone()["id"]
        self.store.q(
            """
            INSERT INTO rating_events (player, fight_id, before, after, reason_codes, rule_version, created)
            VALUES (?, ?, 1000.0, 1016.0, '["win"]', 2, ?)
            """,
            (aid, fid, t - 30),
        )
        self.store.write_flag(aid, "speed", {"too": "fast"})
        self.store.db.commit()

        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = server.server_address[1]
        t_srv = threading.Thread(target=server.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)

            # 1. GET /admin HTML page
            conn.request("GET", "/admin")
            resp_html = conn.getresponse()
            self.assertEqual(resp_html.status, 200)
            self.assertIn("text/html", resp_html.headers.get("Content-Type", ""))
            html_content = resp_html.read().decode()
            self.assertIn("<title>Tekken Dojo Admin</title>", html_content)
            self.assertIn("X-Admin", html_content)
            self.assertIn("loadFlags", html_content)
            self.assertNotIn("http://", html_content)
            self.assertNotIn("https://", html_content)

            # 2. GET /admin/api/account?id=...
            conn.request("GET", f"/admin/api/account?id={aid}")
            resp_acc = conn.getresponse()
            self.assertEqual(resp_acc.status, 200)
            acc_data = json.loads(resp_acc.read().decode())

            # recovery_hash must NOT be present
            self.assertNotIn("recovery_hash", acc_data)
            if "account" in acc_data:
                self.assertNotIn("recovery_hash", acc_data["account"])

            # Must have account id, player_no, name
            self.assertEqual(acc_data["id"], aid)
            self.assertEqual(acc_data["player_no"], 1)
            self.assertEqual(acc_data["name"], "PlayerAccount")

            # Must have fights (last 50) and flags
            self.assertIn("fights", acc_data)
            self.assertEqual(len(acc_data["fights"]), 1)
            self.assertEqual(acc_data["fights"][0]["id"], fid)
            self.assertIn("flags", acc_data)
            self.assertEqual(len(acc_data["flags"]), 1)
            self.assertEqual(acc_data["flags"][0]["kind"], "speed")

            # Lookup by numeric player_no
            conn.request("GET", "/admin/api/account?id=1")
            resp_pno = conn.getresponse()
            self.assertEqual(resp_pno.status, 200)
            pno_data = json.loads(resp_pno.read().decode())
            self.assertEqual(pno_data["id"], aid)

            # Unknown account gets 404
            conn.request("GET", "/admin/api/account?id=nonexistent_id")
            r_404 = conn.getresponse()
            self.assertEqual(r_404.status, 404)
            r_404.read()

            # Missing id gets 400
            conn.request("GET", "/admin/api/account")
            r_400 = conn.getresponse()
            self.assertEqual(r_400.status, 400)
            r_400.read()

            # Ensure NO IPs are present anywhere in responses
            raw_json = json.dumps(acc_data)
            self.assertNotIn("127.0.0.1", raw_json)
            self.assertNotIn("ip", raw_json.lower().replace("description", "").replace("productid", ""))
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_admin_log_retrofit(self):
        """Every admin write (review flag, ban, unban, void) adds an admin_log row in the same transaction."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        # Register accounts
        res_a = self.store.auth_device({"device": "a1" * 32, "name": "AdminTargetA"})
        res_b = self.store.auth_device({"device": "b1" * 32, "name": "AdminTargetB"})
        aid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
        bid = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]

        # Insert a flag
        t = time.time()
        self.store.q(
            "INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, 'speed', '{\"val\":1}', ?, 0)",
            (aid, t),
        )
        flag_id = self.store.q("SELECT id FROM flags WHERE account_id=?", (aid,)).fetchone()["id"]

        # Insert a fight
        dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
        self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), bid))
        f = self.store.fight_start_v2({"defender": bid}, auth=f"Bearer {res_a['token']}")
        fid = f["fight_id"]
        self.store.q("UPDATE fights SET started=? WHERE id=?", (t - 30.0, fid))
        self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_a['token']}")
        self.store.db.commit()

        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = server.server_address[1]
        t_srv = threading.Thread(target=server.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            headers = {"Content-Type": "application/json", "X-Admin": "1"}

            # Initially admin_log is empty
            count0 = self.store.q("SELECT COUNT(*) FROM admin_log").fetchone()[0]
            self.assertEqual(count0, 0)

            # 1. Review flag
            conn.request("POST", "/admin/api/flag/review", json.dumps({"flag_id": flag_id}).encode(), headers)
            r1 = conn.getresponse()
            self.assertEqual(r1.status, 200)
            r1.read()

            log1 = self.store.q("SELECT * FROM admin_log ORDER BY id DESC LIMIT 1").fetchone()
            self.assertEqual(log1["action"], "review_flag")
            self.assertEqual(log1["target"], str(flag_id))
            self.assertEqual(log1["admin"], "local")
            self.assertIn("flag_id", log1["detail"])

            # 2. Ban account - verify body 'admin' is ignored (cannot be spoofed)
            conn.request("POST", "/admin/api/ban", json.dumps({"account_id": aid, "reason_code": "cheating", "length": "permanent", "reason_text": "testing", "admin": "spoofed_admin"}).encode(), headers)
            r2 = conn.getresponse()
            self.assertEqual(r2.status, 200)
            r2.read()

            log2 = self.store.q("SELECT * FROM admin_log ORDER BY id DESC LIMIT 1").fetchone()
            self.assertEqual(log2["action"], "ban")
            self.assertEqual(log2["target"], aid)
            self.assertEqual(log2["admin"], "local")
            self.assertIn("banned", log2["detail"])

            # 3. Unban account
            conn.request("POST", "/admin/api/unban", json.dumps({"account_id": aid, "reason": "testing unban"}).encode(), headers)
            r3 = conn.getresponse()
            self.assertEqual(r3.status, 200)
            r3.read()

            log3 = self.store.q("SELECT * FROM admin_log ORDER BY id DESC LIMIT 1").fetchone()
            self.assertEqual(log3["action"], "unban")
            self.assertEqual(log3["target"], aid)
            self.assertEqual(log3["admin"], "local")
            self.assertIn("ok", log3["detail"])

            # 4. Void fight
            conn.request("POST", "/admin/api/fight/void", json.dumps({"fight_id": fid}).encode(), headers)
            r4 = conn.getresponse()
            self.assertEqual(r4.status, 200)
            r4.read()

            log4 = self.store.q("SELECT * FROM admin_log ORDER BY id DESC LIMIT 1").fetchone()
            self.assertEqual(log4["action"], "void_fight")
            self.assertEqual(log4["target"], str(fid))
            self.assertEqual(log4["admin"], "local")

            # Total rows in admin_log should now be 4
            count4 = self.store.q("SELECT COUNT(*) FROM admin_log").fetchone()[0]
            self.assertEqual(count4, 4)

            # 5. Failed void (conflict 409) does NOT add a row to admin_log
            conn.request("POST", "/admin/api/fight/void", json.dumps({"fight_id": fid}).encode(), headers)
            r5 = conn.getresponse()
            self.assertEqual(r5.status, 409)
            r5.read()

            count5 = self.store.q("SELECT COUNT(*) FROM admin_log").fetchone()[0]
            self.assertEqual(count5, 4)

            # 6. Direct store.admin_log call
            self.store.admin_log("custom_action", "target123", {"note": "test"}, admin="superadmin")
            self.store.db.commit()
            log_last = self.store.q("SELECT * FROM admin_log ORDER BY id DESC LIMIT 1").fetchone()
            self.assertEqual(log_last["action"], "custom_action")
            self.assertEqual(log_last["target"], "target123")
            self.assertEqual(log_last["admin"], "superadmin")
            self.assertEqual(json.loads(log_last["detail"]), {"note": "test"})
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_stats_daily_and_daemon(self):
        """stats_daily table can be aggregated directly via Store method and daemon thread starts."""
        from unittest.mock import patch

        clock = [1770000000.0]  # fixed reference timestamp
        self.store = Store(self.db_path)

        with patch("server.now", side_effect=lambda: clock[0]):
            t = clock[0]
            day_now = int(t) // 86400
            t_today = day_now * 86400 + 3600
            t_yesterday = (day_now - 1) * 86400 + 3600
            t_day5 = (day_now - 5) * 86400 + 3600

            # Insert players/accounts and fights on specific days
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, rating) VALUES ('p1', 1, 'P1', ?, ?, 1000)",
                (t_today, t_today),
            )
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, rating) VALUES ('p2', 2, 'P2', ?, ?, 1000)",
                (t_yesterday, t_yesterday),
            )
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, rating) VALUES ('p3', 3, 'P3', ?, ?, 1000)",
                (t_day5, t_day5),
            )

            # Insert fights
            self.store.q(
                "INSERT INTO fights (id, attacker, defender, started, ended, winner) VALUES (1, 'p1', 'p2', ?, ?, 'p1')",
                (t_today, t_today),
            )
            self.store.q(
                "INSERT INTO fights (id, attacker, defender, started, ended, winner) VALUES (2, 'p1', 'p3', ?, ?, 'p1')",
                (t_today, t_today),
            )
            self.store.q(
                "INSERT INTO fights (id, attacker, defender, started, ended, winner) VALUES (3, 'p2', 'p3', ?, ?, 'p2')",
                (t_yesterday, t_yesterday),
            )
            self.store.db.commit()

            # Direct call to update_stats_daily (only computes today)
            self.store.update_stats_daily(t)
            self.store.db.commit()

            today_str = time.strftime("%Y-%m-%d", time.gmtime(day_now * 86400))
            yesterday_str = time.strftime("%Y-%m-%d", time.gmtime((day_now - 1) * 86400))
            day5_str = time.strftime("%Y-%m-%d", time.gmtime((day_now - 5) * 86400))

            rows = self.store.q("SELECT * FROM stats_daily ORDER BY day ASC").fetchall()
            self.assertEqual(len(rows), 1)

            row_today = self.store.q("SELECT * FROM stats_daily WHERE day=?", (today_str,)).fetchone()
            self.assertIsNotNone(row_today)
            self.assertEqual(row_today["fights"], 2)
            self.assertGreaterEqual(row_today["active_players"], 1)

            # Past days are never recomputed
            self.assertIsNone(self.store.q("SELECT * FROM stats_daily WHERE day=?", (yesterday_str,)).fetchone())

            # Older days are NOT populated automatically
            self.assertIsNone(self.store.q("SELECT * FROM stats_daily WHERE day=?", (day5_str,)).fetchone())

            # Insert an older day's row (e.g. 5 days ago) with historical values
            self.store.q(
                "INSERT INTO stats_daily (day, active_players, fights) VALUES (?, 42, 99)",
                (day5_str,),
            )
            self.store.db.commit()

            # Later run of update_stats_daily must NOT rewrite or alter older rows
            self.store.update_stats_daily(t)
            self.store.db.commit()

            row_day5 = self.store.q("SELECT * FROM stats_daily WHERE day=?", (day5_str,)).fetchone()
            self.assertIsNotNone(row_day5)
            self.assertEqual(row_day5["active_players"], 42)
            self.assertEqual(row_day5["fights"], 99)

            # Total rows should be exactly 2 (today, day5)
            rows2 = self.store.q("SELECT * FROM stats_daily ORDER BY day ASC").fetchall()
            self.assertEqual(len(rows2), 2)

            # Daemon thread startup test
            import threading
            stop_event = threading.Event()
            t_daemon = start_stats_daemon(self.store, interval=3600, stop_event=stop_event)
            self.assertTrue(t_daemon.is_alive())
            self.assertTrue(t_daemon.daemon)
            stop_event.set()
            t_daemon.join(timeout=1.0)

    def test_admin_dashboard_tiles_and_charts(self):
        """Test dashboard tiles (online now, profiles, fights, flags, bans, health) and inline SVG charts."""
        from unittest.mock import patch

        clock = [1770000000.0]
        self.store = Store(self.db_path)

        with patch("server.now", side_effect=lambda: clock[0]):
            t = clock[0]
            day_now = int(t) // 86400
            today_start = day_now * 86400

            # 1. Accounts:
            # - acc1: v2 account (has device), created today, seen 2 min ago (within 5m)
            # - acc2: v1-only account (no device), created today, seen 10 min ago (within 15m)
            # - acc3: created 4 days ago, seen 1 hour ago (within 24h)
            # - acc4: banned account, created 10 days ago, seen 2 days ago
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, status, rating) VALUES ('acc1', 1, 'PlayerOne', ?, ?, 'ok', 1000)",
                (today_start + 100, t - 120),
            )
            self.store.q(
                "INSERT INTO devices (device_hash, account_id, first_seen, last_seen) VALUES ('dev1', 'acc1', ?, ?)",
                (t, t),
            )
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, status, rating) VALUES ('acc2', 2, 'PlayerTwo', ?, ?, 'ok', 1000)",
                (today_start + 200, t - 600),
            )
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, status, rating) VALUES ('acc3', 3, 'PlayerThree', ?, ?, 'ok', 1000)",
                (t - 4 * 86400, t - 3600),
            )
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, status, rating) VALUES ('acc4', 4, 'BannedPlayer', ?, ?, 'banned', 1000)",
                (t - 10 * 86400, t - 2 * 86400),
            )

            # 2. Flags: 1 unreviewed, 1 reviewed
            self.store.q(
                "INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES ('acc1', 'speed', '', ?, 0)",
                (t - 50,),
            )
            self.store.q(
                "INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES ('acc2', 'impossible_damage', '', ?, 1)",
                (t - 100,),
            )

            # 3. Fights today: 3 completed (2 attacker wins, 1 attacker loss) -> 66.7% win rate
            self.store.q(
                "INSERT INTO fights (id, attacker, defender, started, ended, winner, status) VALUES (1, 'acc1', 'acc2', ?, ?, 'acc1', 'ok')",
                (today_start + 300, today_start + 350),
            )
            self.store.q(
                "INSERT INTO fights (id, attacker, defender, started, ended, winner, status) VALUES (2, 'acc1', 'acc3', ?, ?, 'acc1', 'ok')",
                (today_start + 400, today_start + 450),
            )
            self.store.q(
                "INSERT INTO fights (id, attacker, defender, started, ended, winner, status) VALUES (3, 'acc2', 'acc3', ?, ?, 'acc3', 'ok')",
                (today_start + 500, today_start + 550),
            )
            # 1 fight 3 days ago
            self.store.q(
                "INSERT INTO fights (id, attacker, defender, started, ended, winner, status) VALUES (4, 'acc1', 'acc2', ?, ?, 'acc1', 'ok')",
                (t - 3 * 86400, t - 3 * 86400 + 50),
            )
            self.store.db.commit()

            self.store.update_stats_daily(t)
            self.store.db.commit()

            dash = self.store.admin_dashboard()
            self.assertTrue(dash["ok"])

            # Verify Online tile (no duplicate keys)
            online = dash["online"]
            self.assertEqual(online["now"], 1)  # acc1
            self.assertEqual(online["last_15m"], 2)  # acc1, acc2
            self.assertEqual(online["last_24h"], 3)  # acc1, acc2, acc3
            self.assertNotIn("now_5m", online)
            self.assertNotIn("online_now", online)

            # Verify Profiles tile
            prof = dash["profiles"]
            self.assertEqual(prof["total"], 4)
            self.assertEqual(prof["new_today"], 2)  # acc1, acc2
            self.assertEqual(prof["new_this_week"], 3)  # acc1, acc2, acc3
            self.assertEqual(prof["v2"], 1)  # acc1 has device
            self.assertEqual(prof["v1_only"], 3)  # acc2, acc3, acc4

            # Verify Fights tile (no duplicate keys, win rate as single percent field)
            fights = dash["fights"]
            self.assertEqual(fights["today"], 3)
            self.assertEqual(fights["last_7d"], 4)
            self.assertEqual(fights["attacker_win_rate"], 66.7)
            self.assertNotIn("seven_days", fights)
            self.assertNotIn("attacker_win_rate_today", fights)
            self.assertNotIn("attacker_win_rate_pct", fights)

            # Verify Flags tile
            flags = dash["flags"]
            self.assertEqual(flags["unreviewed"], 1)
            self.assertEqual(flags["total"], 2)

            # Verify Bans tile (no duplicate keys)
            bans = dash["bans"]
            self.assertEqual(bans["active"], 1)  # acc4
            self.assertEqual(bans["temp_ending_24h"], 0)
            self.assertNotIn("temporary_ending_24h", bans)

            # Verify Health tile (no duplicate keys)
            health = dash["health"]
            self.assertEqual(health["version"], VERSION)
            self.assertGreaterEqual(health["uptime_s"], 0)
            self.assertIn("db_size", health)
            self.assertIn("wal_size", health)
            self.assertNotIn("db_size_bytes", health)
            self.assertNotIn("wal_size_bytes", health)
            self.assertIsNone(health["last_backup"])  # no backups/ folder

            # Verify Charts (only under charts key, not at root)
            self.assertEqual(len(dash["charts"]["active_players_30d"]), 30)
            self.assertEqual(len(dash["charts"]["fights_30d"]), 30)
            self.assertNotIn("active_players_30d", dash)
            self.assertNotIn("fights_30d", dash)

            # Verify SVG strings
            svg_act = dash["charts_svg"]["active_players"]
            svg_fgt = dash["charts_svg"]["fights"]
            self.assertTrue(svg_act.startswith("<svg"))
            self.assertTrue(svg_fgt.startswith("<svg"))
            self.assertIn("<polyline", svg_act)
            self.assertIn("<polyline", svg_fgt)

    def test_admin_dashboard_backup_detection(self):
        """Health block detects last backup time when a backups/ folder exists with backup files."""
        import shutil

        self.store = Store(self.db_path)
        backups_dir = os.path.join(os.path.dirname(self.store.db_path), "backups")
        os.makedirs(backups_dir, exist_ok=True)
        backup_file = os.path.join(backups_dir, "tekken-20261101-1200.db")

        try:
            with open(backup_file, "w") as f:
                f.write("mock backup db")
            mtime = 1770001234.0
            os.utime(backup_file, (mtime, mtime))

            dash = self.store.admin_dashboard()
            self.assertEqual(dash["health"]["last_backup"], mtime)
            self.assertIn("2026", dash["health"]["last_backup_time"])
        finally:
            if os.path.exists(backups_dir):
                shutil.rmtree(backups_dir)

    def test_admin_dashboard_http_routes_and_security(self):
        """GET /admin/api/dashboard and GET /admin work from localhost, reject remote peers and proxy headers."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        self.store.auth_device({"device": "d1" * 32, "name": "DashPlayer"})
        self.store.update_stats_daily()
        self.store.db.commit()

        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = server.server_address[1]
        t_srv = threading.Thread(target=server.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)

            # 1. GET /admin/api/dashboard succeeds from localhost
            conn.request("GET", "/admin/api/dashboard")
            resp = conn.getresponse()
            self.assertEqual(resp.status, 200)
            self.assertEqual(resp.headers.get("Content-Type"), "application/json")
            data = json.loads(resp.read().decode())
            self.assertTrue(data.get("ok"))
            self.assertIn("online", data)
            self.assertIn("profiles", data)
            self.assertIn("fights", data)
            self.assertIn("flags", data)
            self.assertIn("bans", data)
            self.assertIn("health", data)
            self.assertIn("charts_svg", data)

            # 2. GET /admin serves the home screen with dashboard tiles, charts, and auto-refresh
            conn.request("GET", "/admin")
            resp_html = conn.getresponse()
            self.assertEqual(resp_html.status, 200)
            html_text = resp_html.read().decode()
            self.assertIn("Dashboard Overview", html_text)
            self.assertIn("tileOnlineNow", html_text)
            self.assertIn("chartActiveSvg", html_text)
            self.assertIn("chartFightsSvg", html_text)
            self.assertIn("Auto-refresh: 30s", html_text)
            self.assertIn('href="#flagsQueue"', html_text)
            self.assertIn("loadDashboard", html_text)

            # 3. Tunneled / proxy headers get 404 on /admin/api/dashboard
            for h in ADMIN_PROXY_HEADERS:
                conn.request("GET", "/admin/api/dashboard", headers={h: "1.2.3.4"})
                r_proxy = conn.getresponse()
                self.assertEqual(r_proxy.status, 404, f"Proxy header {h} should be rejected with 404")
                r_proxy.read()

            # 4. Check that no IP addresses are leaked in dashboard JSON
            raw_str = json.dumps(data)
            self.assertNotIn("127.0.0.1", raw_str)
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_admin_player_search_and_query_formats(self):
        """Search by player number (#000123 or 123), case-insensitive name substring, or account id."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            t = clock[0]
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, rating) VALUES ('acc_jin', 1, 'Jin Kazama', ?, ?, 1500)",
                (t - 1000, t - 100),
            )
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, rating) VALUES ('acc_paul', 123, 'Paul Phoenix', ?, ?, 1200)",
                (t - 2000, t - 200),
            )
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, rating) VALUES ('acc_ling', 200, 'Ling Xiaoyu', ?, ?, 1000)",
                (t - 3000, t - 300),
            )
            self.store.db.commit()

            # 1. Search by player number #000123
            res_num1 = self.store.admin_search_players(q="#000123")
            self.assertEqual(len(res_num1["players"]), 1)
            self.assertEqual(res_num1["players"][0]["id"], "acc_paul")
            self.assertEqual(res_num1["players"][0]["player_no"], 123)

            # 2. Search by player number 123
            res_num2 = self.store.admin_search_players(q="123")
            self.assertEqual(len(res_num2["players"]), 1)
            self.assertEqual(res_num2["players"][0]["id"], "acc_paul")

            # 3. Search by case-insensitive name substring 'jin'
            res_sub1 = self.store.admin_search_players(q="jin")
            self.assertEqual(len(res_sub1["players"]), 1)
            self.assertEqual(res_sub1["players"][0]["id"], "acc_jin")

            # Search by uppercase substring 'KAZAMA'
            res_sub2 = self.store.admin_search_players(q="KAZAMA")
            self.assertEqual(len(res_sub2["players"]), 1)
            self.assertEqual(res_sub2["players"][0]["name"], "Jin Kazama")

            # 4. Search by exact account id 'acc_ling'
            res_id = self.store.admin_search_players(q="acc_ling")
            self.assertEqual(len(res_id["players"]), 1)
            self.assertEqual(res_id["players"][0]["id"], "acc_ling")

            # 5. Search with no matches
            res_empty = self.store.admin_search_players(q="NonExistentName999")
            self.assertEqual(len(res_empty["players"]), 0)
            self.assertEqual(res_empty["total"], 0)

            # 6. Search with empty q returns all
            res_all = self.store.admin_search_players(q="")
            self.assertEqual(res_all["total"], 3)
            self.assertEqual(len(res_all["players"]), 3)

    def test_admin_player_paging(self):
        """Paging: 50 per page, verifies pages count, offset, and per_page limits."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            t = clock[0]
            # Insert 105 accounts
            for i in range(1, 106):
                self.store.q(
                    "INSERT INTO accounts (id, player_no, name, created, last_seen, rating) VALUES (?, ?, ?, ?, ?, ?)",
                    (f"acc_{i:03d}", i, f"Player_{i:03d}", t - i * 10, t - i * 5, 1000 + i),
                )
            self.store.db.commit()

            # Page 1: 50 accounts
            p1 = self.store.admin_search_players(page=1)
            self.assertEqual(p1["total"], 105)
            self.assertEqual(p1["page"], 1)
            self.assertEqual(p1["per_page"], 50)
            self.assertEqual(p1["pages"], 3)
            self.assertEqual(len(p1["players"]), 50)

            # Page 2: 50 accounts
            p2 = self.store.admin_search_players(page=2)
            self.assertEqual(p2["page"], 2)
            self.assertEqual(len(p2["players"]), 50)

            # Page 3: 5 accounts
            p3 = self.store.admin_search_players(page=3)
            self.assertEqual(p3["page"], 3)
            self.assertEqual(len(p3["players"]), 5)

            # No overlap between page 1 and page 2
            p1_ids = {p["id"] for p in p1["players"]}
            p2_ids = {p["id"] for p in p2["players"]}
            self.assertTrue(p1_ids.isdisjoint(p2_ids))

    def test_admin_player_sorting(self):
        """Sort by rating, last_seen, or created (asc and desc)."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            t = clock[0]
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, rating) VALUES ('acc1', 1, 'P1', ?, ?, 1500)",
                (t - 1000, t - 300),
            )
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, rating) VALUES ('acc2', 2, 'P2', ?, ?, 1100)",
                (t - 3000, t - 100),
            )
            self.store.q(
                "INSERT INTO accounts (id, player_no, name, created, last_seen, rating) VALUES ('acc3', 3, 'P3', ?, ?, 1800)",
                (t - 2000, t - 200),
            )
            self.store.db.commit()

            # Sort by rating DESC
            r_desc = self.store.admin_search_players(sort="rating", order="desc")
            self.assertEqual([p["id"] for p in r_desc["players"]], ["acc3", "acc1", "acc2"])

            # Sort by rating ASC
            r_asc = self.store.admin_search_players(sort="rating", order="asc")
            self.assertEqual([p["id"] for p in r_asc["players"]], ["acc2", "acc1", "acc3"])

            # Sort by last_seen DESC (most recent first: acc2, acc3, acc1)
            ls_desc = self.store.admin_search_players(sort="last_seen", order="desc")
            self.assertEqual([p["id"] for p in ls_desc["players"]], ["acc2", "acc3", "acc1"])

            # Sort by created DESC (newest first: acc1, acc3, acc2)
            c_desc = self.store.admin_search_players(sort="created", order="desc")
            self.assertEqual([p["id"] for p in c_desc["players"]], ["acc1", "acc3", "acc2"])

    def test_admin_player_profile_contents_and_privacy(self):
        """Profile: player number, name and earlier names, status, created, last seen, rating with 30-day SVG chart from rating_events, attack/defence stats, Dojo team (fighters, levels, total HP), devices (first 8 chars only, bound by recovery), active sessions (created, expires, never hash), flags, fights, admin notes. NEVER leaks recovery_hash, full device hash, or token hash."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            t = clock[0]
            # Register device v2 account
            reg = self.store.auth_device({"device": "e1" * 32, "name": "Jin"})
            acc = self.store.q("SELECT * FROM accounts WHERE name='Jin'").fetchone()
            aid = acc["id"]

            # Change name to record earlier name
            self.store.record_name_change(aid, "Jin Kazama", t=t - 500)

            # Setup Dojo team
            dojo_json = {
                "name": "Kazama Dojo",
                "fighters": [
                    {
                        "productid": "jin_char",
                        "characterInfo": {
                            "progression": {"level": 25},
                            "cachedInfo": {"maxHp": 950},
                        },
                    },
                    {
                        "productid": "hwoarang_char",
                        "characterInfo": {
                            "progression": {"level": 20},
                            "cachedInfo": {"maxHp": 800},
                        },
                    },
                ],
            }
            self.store.q(
                "UPDATE accounts SET dojo=?, atk_fights=10, atk_wins=8, atk_damage=12500, def_fights=5, def_wins=4, def_damage_taken=4200 WHERE id=?",
                (json.dumps(dojo_json), aid),
            )

            # Add a fight with rating event
            self.store.q(
                "INSERT INTO fights (id, attacker, defender, started, ended, winner, rounds_a, rounds_d, rated, status) "
                "VALUES (101, ?, 'def_id', ?, ?, ?, 1, 0, 1, 'ok')",
                (aid, t - 300, t - 250, aid),
            )
            self.store.q(
                "INSERT INTO rating_events (player, fight_id, before, after, reason_codes, rule_version, created) "
                "VALUES (?, 101, 1000.0, 1032.0, '[\"win\"]', 2, ?)",
                (aid, t - 250),
            )
            self.store.q("UPDATE accounts SET rating=1032.0 WHERE id=?", (aid,))

            # Add a flag
            self.store.write_flag(aid, "speed", {"too": "fast"})

            # Add an admin note
            self.store.admin_add_note({"account_id": aid, "text": "Suspected smurf, keep an eye"})

            prof = self.store.admin_account(aid)

            # Check profile fields
            self.assertEqual(prof["id"], aid)
            self.assertEqual(prof["player_no"], acc["player_no"])
            self.assertEqual(prof["player_number"], f"#{acc['player_no']:06d}")
            self.assertEqual(prof["name"], "Jin Kazama")
            self.assertEqual(prof["earlier_names"], ["Jin"])
            self.assertEqual(prof["status"], "ok")
            self.assertGreater(prof["created"], 0)
            self.assertGreater(prof["last_seen"], 0)
            self.assertEqual(prof["rating"], 1032.0)

            # 30-day SVG rating chart from rating_events
            self.assertIn("rating_chart_svg", prof)
            svg = prof["rating_chart_svg"]
            self.assertTrue(svg.startswith("<svg"))
            self.assertIn("<polyline", svg)
            self.assertIn("<circle", svg)
            self.assertEqual(len(prof["rating_history_30d"]), 30)

            # Attack & defence stats
            self.assertEqual(prof["stats"]["attack"]["wins"], 8)
            self.assertEqual(prof["stats"]["attack"]["fights"], 10)
            self.assertEqual(prof["stats"]["attack"]["damage"], 12500)
            self.assertEqual(prof["stats"]["defence"]["wins"], 4)
            self.assertEqual(prof["stats"]["defence"]["fights"], 5)
            self.assertEqual(prof["stats"]["defence"]["damage_taken"], 4200)

            # Current Dojo team
            team = prof["dojo_team"]
            self.assertEqual(team["total_hp"], 1750)
            self.assertEqual(team["count"], 2)
            self.assertEqual(team["fighters"][0]["name"], "jin_char")
            self.assertEqual(team["fighters"][0]["level"], 25)
            self.assertEqual(team["fighters"][0]["hp"], 950)
            self.assertEqual(team["fighters"][1]["name"], "hwoarang_char")
            self.assertEqual(team["fighters"][1]["level"], 20)
            self.assertEqual(team["fighters"][1]["hp"], 800)

            # Devices: first 8 chars only, first and last seen, bound by recovery yes/no
            self.assertGreater(len(prof["devices"]), 0)
            for dev in prof["devices"]:
                self.assertEqual(len(dev["device_hash"]), 8, "Device hash must be exactly 8 characters")
                self.assertIn("first_seen", dev)
                self.assertIn("last_seen", dev)
                self.assertIn("bound_by_recovery", dev)

            # Active sessions: created, expires, NEVER the hash
            self.assertGreater(len(prof["sessions"]), 0)
            for sess in prof["sessions"]:
                self.assertIn("created", sess)
                self.assertIn("expires", sess)
                self.assertNotIn("token", sess)
                self.assertNotIn("token_hash", sess)
                self.assertNotIn("device_hash", sess)

            # Flags & Fights
            self.assertEqual(len(prof["flags"]), 1)
            self.assertEqual(prof["flags"][0]["kind"], "speed")
            self.assertEqual(len(prof["fights"]), 1)
            self.assertEqual(prof["fights"][0]["id"], 101)
            self.assertEqual(prof["fights"][0]["rating_before"], 1000.0)
            self.assertEqual(prof["fights"][0]["rating_after"], 1032.0)
            self.assertEqual(prof["fights"][0]["rating_delta"], 32.0)

            # Admin notes
            self.assertEqual(len(prof["admin_notes"]), 1)
            self.assertEqual(prof["admin_notes"][0]["text"], "Suspected smurf, keep an eye")

            # CRITICAL PRIVACY & SECURITY CHECKS
            self.assertNotIn("recovery_hash", prof)
            if "account" in prof:
                self.assertNotIn("recovery_hash", prof["account"])
            raw_prof_json = json.dumps(prof)
            self.assertNotIn("recovery_hash", raw_prof_json)
            self.assertNotIn(reg["recovery_code"], raw_prof_json)
            import re
            hex64_matches = re.findall(r"[0-9a-fA-F]{64}", raw_prof_json)
            self.assertEqual(hex64_matches, [], "Full 64-char hashes must not be exposed in profile JSON")

    def test_admin_notes_and_isolation_from_players(self):
        """Admin notes: add, list, admin_log entry, never shown to players via /v1/me or /v2/me."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            t = clock[0]
            reg = self.store.auth_device({"device": "b2" * 32, "name": "NotesPlayer"})
            tok = reg["token"]
            acc = self.store.q("SELECT * FROM accounts WHERE name='NotesPlayer'").fetchone()
            aid = acc["id"]

            # Validation: missing account_id or text
            with self.assertRaises(ApiError) as cm:
                self.store.admin_add_note({"account_id": "", "text": "hello"})
            self.assertEqual(cm.exception.status, 400)
            with self.assertRaises(ApiError) as cm:
                self.store.admin_add_note({"account_id": aid, "text": "   "})
            self.assertEqual(cm.exception.status, 400)
            with self.assertRaises(ApiError) as cm:
                self.store.admin_add_note({"account_id": "nonexistent_acc", "text": "hello"})
            self.assertEqual(cm.exception.status, 404)

            # Add two notes
            res1 = self.store.admin_add_note({"account_id": aid, "text": "First observation"}, admin="admin_user")
            self.assertTrue(res1["ok"])
            clock[0] += 10
            res2 = self.store.admin_add_note({"account_id": aid, "text": "Second observation"}, admin="admin_user")
            self.assertTrue(res2["ok"])

            # Verify admin_log rows added for each note write
            logs = self.store.q("SELECT * FROM admin_log WHERE action='add_note' ORDER BY id ASC").fetchall()
            self.assertEqual(len(logs), 2)
            self.assertEqual(logs[0]["target"], aid)
            self.assertEqual(logs[0]["admin"], "admin_user")
            self.assertIn("First observation", logs[0]["detail"])

            # List notes via admin_get_notes
            notes_res = self.store.admin_get_notes(aid)
            self.assertTrue(notes_res["ok"])
            self.assertEqual(len(notes_res["notes"]), 2)
            self.assertEqual(notes_res["notes"][0]["text"], "Second observation")
            self.assertEqual(notes_res["notes"][1]["text"], "First observation")

            # Check that player endpoints NEVER leak admin notes
            me_v2_resp = self.store.me_v2({"Authorization": f"Bearer {tok}"})
            self.assertNotIn("notes", me_v2_resp)
            self.assertNotIn("admin_notes", me_v2_resp)
            self.assertNotIn("First observation", json.dumps(me_v2_resp))

    def test_admin_revoke_sessions(self):
        """Revoke sessions deletes all of the account's sessions, logs to admin_log, invalidates tokens."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            reg = self.store.auth_device({"device": "c3" * 32, "name": "RevokePlayer"})
            tok = reg["token"]
            acc = self.store.q("SELECT * FROM accounts WHERE name='RevokePlayer'").fetchone()
            aid = acc["id"]

            # Token is currently valid
            me1 = self.store.me_v2({"Authorization": f"Bearer {tok}"})
            self.assertEqual(me1["name"], "RevokePlayer")

            # Verify sessions count is 1
            sess_cnt = self.store.q("SELECT COUNT(*) FROM sessions WHERE account_id=?", (aid,)).fetchone()[0]
            self.assertEqual(sess_cnt, 1)

            # Revoke sessions
            rev_res = self.store.admin_revoke_sessions({"account_id": aid}, admin="moderator")
            self.assertTrue(rev_res["ok"])
            self.assertEqual(rev_res["revoked_count"], 1)

            # Sessions table should now have 0 rows for this account
            sess_cnt_after = self.store.q("SELECT COUNT(*) FROM sessions WHERE account_id=?", (aid,)).fetchone()[0]
            self.assertEqual(sess_cnt_after, 0)

            # Token is now invalid (401)
            with self.assertRaises(ApiError) as cm:
                self.store.me_v2({"Authorization": f"Bearer {tok}"})
            self.assertEqual(cm.exception.status, 401)

            # Verify admin_log audit entry
            log_row = self.store.q("SELECT * FROM admin_log WHERE action='revoke_sessions' AND target=?", (aid,)).fetchone()
            self.assertIsNotNone(log_row)
            self.assertEqual(log_row["admin"], "moderator")
            self.assertIn('"revoked_count": 1', log_row["detail"])

    def test_admin_name_history(self):
        """name_history table written whenever a name changes, reflected in profile earlier_names."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            # 1. Register v1 player
            r = self.store.register({"playerId": "p_name1", "name": "OriginalName"}, "127.0.0.1")
            tok = r["token"]

            # Re-register with new name
            clock[0] += 100
            self.store.register({"playerId": "p_name1", "token": tok, "name": "NewNameViaRegister"}, "127.0.0.1")

            # Verify name_history has "OriginalName"
            hist1 = self.store.q("SELECT * FROM name_history WHERE account_id='p_name1' ORDER BY id ASC").fetchall()
            self.assertEqual(len(hist1), 1)
            self.assertEqual(hist1[0]["name"], "OriginalName")

            # Put Dojo with another name change
            clock[0] += 100
            self.store.put_dojo({
                "playerId": "p_name1",
                "token": tok,
                "name": "DojoName",
                "dojo": {"fighters": [{"productid": "f1", "characterInfo": {"progression": {"level": 1}}}]},
            })

            # Verify name_history now has both "OriginalName" and "NewNameViaRegister"
            hist2 = self.store.q("SELECT * FROM name_history WHERE account_id='p_name1' ORDER BY id ASC").fetchall()
            self.assertEqual(len(hist2), 2)
            self.assertEqual(hist2[0]["name"], "OriginalName")
            self.assertEqual(hist2[1]["name"], "NewNameViaRegister")

            # Profile reflects earlier_names and current name
            prof = self.store.admin_account("p_name1")
            self.assertEqual(prof["name"], "DojoName")
            self.assertEqual(prof["earlier_names"], ["OriginalName", "NewNameViaRegister"])
            self.assertEqual(len(prof["name_history"]), 2)

    def test_admin_http_endpoints_and_security(self):
        """HTTP endpoints /admin/api/players, /admin/api/notes, /admin/api/sessions/revoke.
        Verifies localhost only, X-Admin header check, proxy header blocking, and UI HTML elements."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        reg = self.store.auth_device({"device": "d4" * 32, "name": "HttpAdminPlayer"})
        acc = self.store.q("SELECT * FROM accounts WHERE name='HttpAdminPlayer'").fetchone()
        aid = acc["id"]

        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = server.server_address[1]
        t_srv = threading.Thread(target=server.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)

            # 1. GET /admin/api/players search
            conn.request("GET", "/admin/api/players?q=HttpAdminPlayer")
            res_srch = conn.getresponse()
            self.assertEqual(res_srch.status, 200)
            data_srch = json.loads(res_srch.read().decode())
            self.assertTrue(data_srch["ok"])
            self.assertEqual(len(data_srch["players"]), 1)
            self.assertEqual(data_srch["players"][0]["id"], aid)

            # 2. POST /admin/api/notes requires X-Admin: 1
            conn.request(
                "POST",
                "/admin/api/notes",
                body=json.dumps({"account_id": aid, "text": "Note via HTTP"}),
                headers={"Content-Type": "application/json"},  # Missing X-Admin
            )
            res_csrf = conn.getresponse()
            self.assertEqual(res_csrf.status, 403)
            res_csrf.read()

            # With X-Admin: 1 succeeds
            conn.request(
                "POST",
                "/admin/api/notes",
                body=json.dumps({"account_id": aid, "text": "Note via HTTP"}),
                headers={"Content-Type": "application/json", "X-Admin": "1"},
            )
            res_note = conn.getresponse()
            self.assertEqual(res_note.status, 200)
            data_note = json.loads(res_note.read().decode())
            self.assertTrue(data_note["ok"])

            # 3. POST /admin/api/sessions/revoke
            conn.request(
                "POST",
                "/admin/api/sessions/revoke",
                body=json.dumps({"account_id": aid}),
                headers={"Content-Type": "application/json", "X-Admin": "1"},
            )
            res_rev = conn.getresponse()
            self.assertEqual(res_rev.status, 200)
            data_rev = json.loads(res_rev.read().decode())
            self.assertTrue(data_rev["ok"])

            # 4. Proxy headers get 404
            for h in ADMIN_PROXY_HEADERS:
                conn.request("GET", "/admin/api/players", headers={h: "1.1.1.1"})
                r_p = conn.getresponse()
                self.assertEqual(r_p.status, 404)
                r_p.read()

            # 5. UI HTML page includes all new components
            conn.request("GET", "/admin")
            r_html = conn.getresponse()
            self.assertEqual(r_html.status, 200)
            html = r_html.read().decode()
            self.assertIn("Player Search &amp; Directory", html)
            self.assertIn("loadPlayers", html)
            self.assertIn("accountRatingChart", html)
            self.assertIn("accountEarlierNames", html)
            self.assertIn("accountDojoBody", html)
            self.assertIn("accountDevicesBody", html)
            self.assertIn("accountSessionsBody", html)
            self.assertIn("accountNotesBody", html)
            self.assertIn("revokeSessions", html)
            self.assertIn("addAdminNote", html)
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_admin_ban_reasons_and_lengths(self):
        """Ban requires reason_code from allowed set, length from allowed set, and creates bans row."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            t = clock[0]
            # Register account with device
            reg = self.store.auth_device({"device": "e1" * 32, "name": "Bannable"})
            acc = self.store.q("SELECT * FROM accounts WHERE name='Bannable'").fetchone()
            aid = acc["id"]

            # 1. Validation errors
            with self.assertRaises(ApiError) as cm:
                self.store.admin_ban({"account_id": aid, "reason_code": "invalid_reason", "length": "1h"})
            self.assertEqual(cm.exception.status, 400)

            with self.assertRaises(ApiError) as cm:
                self.store.admin_ban({"account_id": aid, "reason_code": "cheating", "length": "invalid_len"})
            self.assertEqual(cm.exception.status, 400)

            with self.assertRaises(ApiError) as cm:
                self.store.admin_ban({"account_id": "nonexistent", "reason_code": "cheating", "length": "1h"})
            self.assertEqual(cm.exception.status, 404)

            # 2. Test each valid reason code
            for rc in ("cheating", "win_trading", "abuse", "multi_accounting", "other"):
                res = self.store.admin_ban({
                    "account_id": aid,
                    "reason_code": rc,
                    "reason_text": f"details for {rc}",
                    "length": "permanent",
                }, admin="mod1")
                self.assertTrue(res["ok"])
                self.assertEqual(res["status"], "banned")
                ban_row = self.store.q("SELECT * FROM bans WHERE id=?", (res["ban_id"],)).fetchone()
                self.assertEqual(ban_row["reason_code"], rc)
                self.assertEqual(ban_row["reason_text"], f"details for {rc}")
                self.assertIsNone(ban_row["ends"])
                self.assertEqual(ban_row["created_by"], "mod1")

            # 3. Test each valid length
            len_map = {
                "1h": 3600.0,
                "1d": 86400.0,
                "7d": 7 * 86400.0,
                "30d": 30 * 86400.0,
                "permanent": None,
            }
            for l_str, dur in len_map.items():
                clock[0] += 10
                t_now = clock[0]
                res = self.store.admin_ban({
                    "account_id": aid,
                    "reason_code": "cheating",
                    "reason_text": "speed hack",
                    "length": l_str,
                }, admin="mod2")
                self.assertTrue(res["ok"])
                ban_row = self.store.q("SELECT * FROM bans WHERE id=?", (res["ban_id"],)).fetchone()
                if dur is None:
                    self.assertIsNone(ban_row["ends"])
                else:
                    self.assertAlmostEqual(ban_row["ends"], t_now + dur, places=2)

            # Check accounts and players table
            acc_after = self.store.q("SELECT * FROM accounts WHERE id=?", (aid,)).fetchone()
            p_after = self.store.q("SELECT * FROM players WHERE id=?", (aid,)).fetchone()
            self.assertEqual(acc_after["status"], "banned")
            self.assertEqual(p_after["banned"], 1)

            # Check admin_log
            log_row = self.store.q("SELECT * FROM admin_log WHERE action='ban' AND target=? ORDER BY id DESC LIMIT 1", (aid,)).fetchone()
            self.assertEqual(log_row["admin"], "mod2")
            self.assertIn("banned", log_row["detail"])

    def test_admin_unban_with_reason(self):
        """Unban requires a reason, lifts active ban with lifted_reason, restores status, and logs to admin_log."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            reg = self.store.auth_device({"device": "f1" * 32, "name": "Unbannable"})
            acc = self.store.q("SELECT * FROM accounts WHERE name='Unbannable'").fetchone()
            aid = acc["id"]

            self.store.admin_ban({
                "account_id": aid,
                "reason_code": "abuse",
                "length": "permanent",
                "reason_text": "bad language",
            }, admin="mod")

            # Missing reason on unban raises 400
            with self.assertRaises(ApiError) as cm:
                self.store.admin_unban({"account_id": aid, "reason": ""})
            self.assertEqual(cm.exception.status, 400)

            # Unban with reason
            clock[0] += 100
            unban_res = self.store.admin_unban({"account_id": aid, "reason": "apologized"}, admin="admin_alice")
            self.assertTrue(unban_res["ok"])
            self.assertEqual(unban_res["status"], "ok")

            # Verify bans table row has lifted_at and lifted_reason
            ban_row = self.store.q("SELECT * FROM bans WHERE account_id=? ORDER BY id DESC LIMIT 1", (aid,)).fetchone()
            self.assertIsNotNone(ban_row["lifted_at"])
            self.assertEqual(ban_row["lifted_reason"], "apologized")

            # Verify accounts and players tables restored
            acc_after = self.store.q("SELECT * FROM accounts WHERE id=?", (aid,)).fetchone()
            p_after = self.store.q("SELECT * FROM players WHERE id=?", (aid,)).fetchone()
            self.assertEqual(acc_after["status"], "ok")
            self.assertEqual(p_after["banned"], 0)

            # Verify banned_devices cleared
            b_cnt = self.store.q("SELECT COUNT(*) FROM banned_devices WHERE account_id=?", (aid,)).fetchone()[0]
            self.assertEqual(b_cnt, 0)

            # Verify admin_log
            log_row = self.store.q("SELECT * FROM admin_log WHERE action='unban' AND target=?", (aid,)).fetchone()
            self.assertEqual(log_row["admin"], "admin_alice")
            self.assertIn("apologized", log_row["detail"])

    def test_cli_ban_and_unban(self):
        """CLI arguments work as permanent ban / unban with reason 'cli'."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            reg = self.store.auth_device({"device": "a7" * 32, "name": "CliPlayer"})
            aid = self.store.q("SELECT id FROM accounts WHERE name='CliPlayer'").fetchone()["id"]

            # Store admin_ban called with string (like CLI)
            res_ban = self.store.admin_ban(aid, admin="cli")
            self.assertEqual(res_ban["status"], "banned")
            ban_row = self.store.q("SELECT * FROM bans WHERE account_id=?", (aid,)).fetchone()
            self.assertEqual(ban_row["reason_code"], "other")
            self.assertEqual(ban_row["reason_text"], "cli")
            self.assertIsNone(ban_row["ends"])

            # Store admin_unban called with string (like CLI)
            clock[0] += 10
            res_unban = self.store.admin_unban(aid, admin="cli")
            self.assertEqual(res_unban["status"], "ok")
            ban_row_after = self.store.q("SELECT * FROM bans WHERE account_id=?", (aid,)).fetchone()
            self.assertEqual(ban_row_after["lifted_reason"], "cli")

    def test_temporary_ban_auto_expiry_on_all_auth_paths(self):
        """Temporary bans lift themselves on every auth path: v1 auth, auth_v2, auth_device, auth_recover."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            # 1. Setup v1 player
            r_v1 = self.store.register({"playerId": "v1_player", "name": "V1Player"}, "127.0.0.1")
            tok_v1 = r_v1["token"]

            # Ban v1 player for 1 hour
            t_start = clock[0]
            self.store.admin_ban({"account_id": "v1_player", "reason_code": "cheating", "length": "1h"})

            # Before expiry (t + 1800s): v1 auth gets 403
            clock[0] = t_start + 1800
            with self.assertRaises(ApiError) as cm:
                self.store.auth({"playerId": "v1_player", "token": tok_v1})
            self.assertEqual(cm.exception.status, 403)

            # After expiry (t + 3601s): v1 auth lifts the ban and succeeds
            clock[0] = t_start + 3601
            row_v1 = self.store.auth({"playerId": "v1_player", "token": tok_v1})
            self.assertEqual(row_v1["banned"], 0)
            ban_v1 = self.store.q("SELECT * FROM bans WHERE account_id='v1_player'").fetchone()
            self.assertIsNotNone(ban_v1["lifted_at"])
            self.assertEqual(ban_v1["lifted_reason"], "expired")
            acc_v1 = self.store.q("SELECT status FROM accounts WHERE id='v1_player'").fetchone()
            self.assertEqual(acc_v1["status"], "ok")

            # 2. Setup v2 player for auth_v2 (bearer token)
            clock[0] = 1770100000.0
            t2 = clock[0]
            reg_v2 = self.store.auth_device({"device": "b1" * 32, "name": "V2Player"})
            tok_v2 = reg_v2["token"]
            aid_v2 = self.store.q("SELECT id FROM accounts WHERE name='V2Player'").fetchone()["id"]

            self.store.admin_ban({"account_id": aid_v2, "reason_code": "abuse", "length": "1d"})

            # Before expiry: me_v2 gets 403
            clock[0] = t2 + 3600
            with self.assertRaises(ApiError) as cm:
                self.store.me_v2(f"Bearer {tok_v2}")
            self.assertEqual(cm.exception.status, 403)

            # After expiry: me_v2 lifts ban and succeeds
            clock[0] = t2 + 86401
            me_resp = self.store.me_v2(f"Bearer {tok_v2}")
            self.assertEqual(me_resp["name"], "V2Player")
            ban_v2 = self.store.q("SELECT * FROM bans WHERE account_id=?", (aid_v2,)).fetchone()
            self.assertEqual(ban_v2["lifted_reason"], "expired")

            # 3. Setup device auth path
            clock[0] = 1770200000.0
            t3 = clock[0]
            dev_str = "c1" * 32
            reg_dev = self.store.auth_device({"device": dev_str, "name": "DevPlayer"})
            aid_dev = self.store.q("SELECT id FROM accounts WHERE name='DevPlayer'").fetchone()["id"]

            self.store.admin_ban({"account_id": aid_dev, "reason_code": "win_trading", "length": "7d"})

            # Before expiry: auth_device gets 403
            clock[0] = t3 + 1000
            with self.assertRaises(ApiError) as cm:
                self.store.auth_device({"device": dev_str})
            self.assertEqual(cm.exception.status, 403)

            # After expiry: auth_device lifts ban and succeeds
            clock[0] = t3 + 7 * 86400 + 1
            res_dev_ok = self.store.auth_device({"device": dev_str})
            self.assertIn("token", res_dev_ok)
            acc_dev = self.store.q("SELECT status FROM accounts WHERE id=?", (aid_dev,)).fetchone()
            self.assertEqual(acc_dev["status"], "ok")

            # 4. Setup auth_recover path
            clock[0] = 1770300000.0
            t4 = clock[0]
            reg_rec = self.store.auth_device({"device": "d1" * 32, "name": "RecPlayer"})
            rec_code = reg_rec["recovery_code"]
            aid_rec = self.store.q("SELECT id FROM accounts WHERE name='RecPlayer'").fetchone()["id"]

            self.store.admin_ban({"account_id": aid_rec, "reason_code": "multi_accounting", "length": "30d"})

            # Before expiry: auth_recover gets 403
            clock[0] = t4 + 1000
            with self.assertRaises(ApiError) as cm:
                self.store.auth_recover({"recovery_code": rec_code, "device": "d2" * 32})
            self.assertEqual(cm.exception.status, 403)

            # After expiry: auth_recover lifts ban and succeeds
            clock[0] = t4 + 30 * 86400 + 1
            res_rec_ok = self.store.auth_recover({"recovery_code": rec_code, "device": "d2" * 32})
            self.assertIn("token", res_rec_ok)
            acc_rec = self.store.q("SELECT status FROM accounts WHERE id=?", (aid_rec,)).fetchone()
            self.assertEqual(acc_rec["status"], "ok")

    def test_device_ban_and_reinstall_prevention(self):
        """Banning an account bans all its devices, preventing new account creation or logins from that device."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            dev_hex = "f9" * 32
            reg = self.store.auth_device({"device": dev_hex, "name": "DeviceBannedUser"})
            acc = self.store.q("SELECT * FROM accounts WHERE name='DeviceBannedUser'").fetchone()
            aid = acc["id"]

            dev_hash = hmac.new(self.store.secret, dev_hex.encode(), hashlib.sha256).hexdigest()

            # Ban account
            self.store.admin_ban({"account_id": aid, "reason_code": "cheating", "length": "permanent"})

            # Verify device hash is in banned_devices
            b_row = self.store.q("SELECT * FROM banned_devices WHERE device_hash=?", (dev_hash,)).fetchone()
            self.assertIsNotNone(b_row)
            self.assertEqual(b_row["account_id"], aid)

            # Calling auth_device with same device returns 403
            with self.assertRaises(ApiError) as cm:
                self.store.auth_device({"device": dev_hex})
            self.assertEqual(cm.exception.status, 403)

            # Simulate app wipe: user tries to register fresh new account with same hardware
            with self.assertRaises(ApiError) as cm:
                self.store.auth_device({"device": dev_hex, "name": "FreshNewUser"})
            self.assertEqual(cm.exception.status, 403)

            # No new accounts created
            acc_count = self.store.q("SELECT COUNT(*) FROM accounts").fetchone()[0]
            self.assertEqual(acc_count, 1)

            # After unban, device is no longer banned
            self.store.admin_unban({"account_id": aid, "reason": "unbanned device"})
            res_unbanned = self.store.auth_device({"device": dev_hex})
            self.assertIn("token", res_unbanned)

    def test_shadow_ban_and_matchmaking_isolation(self):
        """Shadow ban sets status='flagged', hidden from /v2/leaderboard, and isolated in /v1/opponents & /v2/fight/start."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            t = clock[0]
            # Register 4 accounts:
            # - p_clean1, p_clean2 (normal status 'ok')
            # - p_flag1, p_flag2 (shadow banned status 'flagged')
            reg_c1 = self.store.register({"playerId": "clean1", "name": "CleanOne"}, "127.0.0.1")
            reg_c2 = self.store.register({"playerId": "clean2", "name": "CleanTwo"}, "127.0.0.1")
            reg_f1 = self.store.register({"playerId": "flag1", "name": "FlagOne"}, "127.0.0.1")
            reg_f2 = self.store.register({"playerId": "flag2", "name": "FlagTwo"}, "127.0.0.1")

            tok_c1, tok_c2 = reg_c1["token"], reg_c2["token"]
            tok_f1, tok_f2 = reg_f1["token"], reg_f2["token"]

            # Shadow ban f1 and f2
            res_sb = self.store.admin_shadow_ban({"account_id": "flag1", "reason": "suspected win trader"})
            self.assertTrue(res_sb["ok"])
            self.assertEqual(res_sb["status"], "flagged")
            self.store.admin_shadow_ban({"account_id": "flag2", "reason": "suspected win trader"})

            # Check status
            self.assertEqual(self.store.q("SELECT status FROM accounts WHERE id='flag1'").fetchone()["status"], "flagged")
            self.assertEqual(self.store.q("SELECT status FROM accounts WHERE id='flag2'").fetchone()["status"], "flagged")
            # In players table, banned stays 0 (player is not told)
            self.assertEqual(self.store.q("SELECT banned FROM players WHERE id='flag1'").fetchone()["banned"], 0)

            # Check admin_log
            log_sb = self.store.q("SELECT * FROM admin_log WHERE action='shadow_ban' AND target='flag1'").fetchone()
            self.assertIsNotNone(log_sb)

            # Leaderboard v2 hides flagged accounts
            lb_resp = self.store.leaderboard_v2()
            lb_ids = [entry["PlayFabId"] for entry in lb_resp["Leaderboard"]]
            self.assertIn("clean1", lb_ids)
            self.assertIn("clean2", lb_ids)
            self.assertNotIn("flag1", lb_ids)
            self.assertNotIn("flag2", lb_ids)

            # Put dojo for all 4
            dojo_team = {"fighters": [{"productid": "paul", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
            self.store.put_dojo({"playerId": "clean1", "token": tok_c1, "dojo": dojo_team})
            self.store.put_dojo({"playerId": "clean2", "token": tok_c2, "dojo": dojo_team})
            self.store.put_dojo({"playerId": "flag1", "token": tok_f1, "dojo": dojo_team})
            self.store.put_dojo({"playerId": "flag2", "token": tok_f2, "dojo": dojo_team})

            # /v1/opponents:
            # Clean caller (clean1) must ONLY see clean defenders (clean2)
            opps_clean = self.store.opponents({"playerId": "clean1", "token": tok_c1, "count": 10})
            clean_opp_ids = [o["playerid"] for o in opps_clean["opponents"]]
            self.assertIn("clean2", clean_opp_ids)
            self.assertNotIn("flag1", clean_opp_ids)
            self.assertNotIn("flag2", clean_opp_ids)

            # Flagged caller (flag1) must ONLY see flagged defenders (flag2)
            opps_flag = self.store.opponents({"playerId": "flag1", "token": tok_f1, "count": 10})
            flag_opp_ids = [o["playerid"] for o in opps_flag["opponents"]]
            self.assertIn("flag2", flag_opp_ids)
            self.assertNotIn("clean1", flag_opp_ids)
            self.assertNotIn("clean2", flag_opp_ids)

            # v2 fight/start matchmaking checks
            # Create v2 tokens for clean1 and flag1
            dev_c1 = self.store.auth_device({"device": "c1" * 32, "legacy_id": "clean1", "legacy_token": tok_c1})["token"]
            dev_f1 = self.store.auth_device({"device": "f1" * 32, "legacy_id": "flag1", "legacy_token": tok_f1})["token"]

            # Clean attacker vs Flagged defender -> 403
            with self.assertRaises(ApiError) as cm:
                self.store.fight_start_v2({"defender": "flag2"}, auth=f"Bearer {dev_c1}")
            self.assertEqual(cm.exception.status, 403)

            # Flagged attacker vs Clean defender -> 403
            with self.assertRaises(ApiError) as cm:
                self.store.fight_start_v2({"defender": "clean2"}, auth=f"Bearer {dev_f1}")
            self.assertEqual(cm.exception.status, 403)

            # Clean vs Clean succeeds
            f_clean = self.store.fight_start_v2({"defender": "clean2"}, auth=f"Bearer {dev_c1}")
            self.assertIn("fight_id", f_clean)

            # Flagged vs Flagged succeeds
            f_flag = self.store.fight_start_v2({"defender": "flag2"}, auth=f"Bearer {dev_f1}")
            self.assertIn("fight_id", f_flag)

    def test_rename_action(self):
        """Rename action resets name to 'Fighter #<player_no>', writes name_history, and logs to admin_log."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            r = self.store.register({"playerId": "bad_name_user", "name": "OffensiveName123"}, "127.0.0.1")
            acc = self.store.q("SELECT * FROM accounts WHERE id='bad_name_user'").fetchone()
            p_no = acc["player_no"]

            res_rename = self.store.admin_rename({"account_id": "bad_name_user", "reason": "inappropriate"}, admin="mod")
            self.assertTrue(res_rename["ok"])
            expected_name = f"Fighter #{p_no}"
            self.assertEqual(res_rename["name"], expected_name)
            self.assertEqual(res_rename["old_name"], "OffensiveName123")

            # Check accounts and players tables
            self.assertEqual(self.store.q("SELECT name FROM accounts WHERE id='bad_name_user'").fetchone()["name"], expected_name)
            self.assertEqual(self.store.q("SELECT name FROM players WHERE id='bad_name_user'").fetchone()["name"], expected_name)

            # Check name_history
            hist = self.store.q("SELECT * FROM name_history WHERE account_id='bad_name_user'").fetchall()
            self.assertEqual(len(hist), 1)
            self.assertEqual(hist[0]["name"], "OffensiveName123")

            # Check admin_log
            log_row = self.store.q("SELECT * FROM admin_log WHERE action='rename' AND target='bad_name_user'").fetchone()
            self.assertEqual(log_row["admin"], "mod")
            self.assertIn(expected_name, log_row["detail"])

    def test_reset_rating_action(self):
        """Reset rating sets exact value, requires reason, writes rating_events with reason_codes ['admin'], and keeps SUM==rating."""
        from unittest.mock import patch
        clock = [1770000000.0]
        self.store = Store(self.db_path)
        with patch("server.now", side_effect=lambda: clock[0]):
            r1 = self.store.register({"playerId": "rate_user", "name": "RateUser"}, "127.0.0.1")
            aid = "rate_user"

            # Missing reason raises 400
            with self.assertRaises(ApiError) as cm:
                self.store.admin_reset_rating({"account_id": aid, "rating": 1200})
            self.assertEqual(cm.exception.status, 400)

            # 1. Reset to custom rating (e.g. 1350.0)
            res1 = self.store.admin_reset_rating({"account_id": aid, "rating": 1350.0, "reason": "tournament adjustment"}, admin="admin1")
            self.assertTrue(res1["ok"])
            self.assertEqual(res1["rating"], 1350.0)
            self.assertEqual(res1["before"], 1000.0)

            # Check accounts and players
            self.assertEqual(self.store.q("SELECT rating FROM accounts WHERE id=?", (aid,)).fetchone()["rating"], 1350.0)
            self.assertEqual(self.store.q("SELECT rating FROM players WHERE id=?", (aid,)).fetchone()["rating"], 1350.0)

            # Check rating_events
            ev1 = self.store.q("SELECT * FROM rating_events WHERE player=? ORDER BY id DESC LIMIT 1", (aid,)).fetchone()
            self.assertEqual(ev1["before"], 1000.0)
            self.assertEqual(ev1["after"], 1350.0)
            self.assertEqual(json.loads(ev1["reason_codes"]), ["admin"])

            # Verify SUM(after - before) == rating
            sum1 = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (aid,)).fetchone()[0]
            self.assertAlmostEqual(sum1, 1350.0, places=6)

            # 2. Reset back to default (omitted rating defaults to START_RATING)
            clock[0] += 50
            res2 = self.store.admin_reset_rating({"account_id": aid, "reason": "rating reset penalty"}, admin="admin2")
            self.assertEqual(res2["rating"], START_RATING)
            self.assertEqual(res2["before"], 1350.0)

            sum2 = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (aid,)).fetchone()[0]
            self.assertAlmostEqual(sum2, START_RATING, places=6)

            # Check admin_log
            log2 = self.store.q("SELECT * FROM admin_log WHERE action='reset_rating' AND target=? ORDER BY id DESC LIMIT 1", (aid,)).fetchone()
            self.assertEqual(log2["admin"], "admin2")
            self.assertIn("rating reset penalty", log2["detail"])

    def test_admin_ui_player_actions_and_forms(self):
        """Admin HTML includes buttons and forms for all Task A3 actions."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = server.server_address[1]
        t_srv = threading.Thread(target=server.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            conn.request("GET", "/admin")
            resp = conn.getresponse()
            self.assertEqual(resp.status, 200)
            html = resp.read().decode()

            # Verify Ban form components
            self.assertIn("banFormBox", html)
            self.assertIn("banReasonCode", html)
            self.assertIn("cheating", html)
            self.assertIn("win_trading", html)
            self.assertIn("abuse", html)
            self.assertIn("multi_accounting", html)
            self.assertIn("banLength", html)
            self.assertIn("banReasonText", html)
            self.assertIn("submitBan", html)
            self.assertIn("toggleBanForm", html)

            # Verify Reset Rating components
            self.assertIn("resetRatingBox", html)
            self.assertIn("resetRatingValue", html)
            self.assertIn("resetRatingReason", html)
            self.assertIn("submitResetRating", html)
            self.assertIn("toggleResetRatingForm", html)

            # Verify Shadow ban & Rename actions
            self.assertIn("shadowBanAccount", html)
            self.assertIn("renameAccount", html)
            self.assertIn("badge-flagged", html)
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_admin_flags_grouping_and_counts(self):
        """Flag queue: grouped by account with counts, newest first."""
        self.store = Store(self.db_path)
        # Register 3 accounts
        acc_a = self.store.register({"playerId": "group_acc_a", "name": "Alice"}, "127.0.0.1")
        acc_b = self.store.register({"playerId": "group_acc_b", "name": "Bob"}, "127.0.0.1")
        acc_c = self.store.register({"playerId": "group_acc_c", "name": "Charlie"}, "127.0.0.1")
        aid_a = acc_a["playerId"]
        aid_b = acc_b["playerId"]
        aid_c = acc_c["playerId"]

        # Insert flags
        # Acc A: flag1 (t=100, unreviewed), flag2 (t=200, reviewed, with fight_id)
        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, ?, ?, ?, ?)",
                     (aid_a, "impossible_damage", json.dumps({"fight_id": 101}), 100.0, 0))
        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, ?, ?, ?, ?)",
                     (aid_a, "win_without_ko", json.dumps({"fight_id": 102}), 200.0, 1))

        # Acc B: flag3 (t=300, unreviewed), flag4 (t=400, unreviewed)
        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, ?, ?, ?, ?)",
                     (aid_b, "too_fast", json.dumps({"fight_id": 103}), 300.0, 0))
        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, ?, ?, ?, ?)",
                     (aid_b, "win_rate", "", 400.0, 0))

        # Acc C: flag5 (t=50, reviewed)
        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, ?, ?, ?, ?)",
                     (aid_c, "win_without_ko", "", 50.0, 1))

        res = self.store.admin_flags()
        self.assertTrue(res["ok"])
        self.assertEqual(len(res["flags"]), 5)

        # Check grouped accounts
        grouped = res["grouped"]
        self.assertEqual(len(grouped), 3)

        # Order newest first (max flag timestamp for account):
        # Acc B has newest flag at 400.0 -> index 0
        # Acc A has newest flag at 200.0 -> index 1
        # Acc C has newest flag at 50.0  -> index 2
        self.assertEqual(grouped[0]["account_id"], aid_b)
        self.assertEqual(grouped[0]["count"], 2)
        self.assertEqual(grouped[0]["unreviewed_count"], 2)
        self.assertEqual(grouped[0]["newest_at"], 400.0)
        # Flags inside Acc B group ordered newest first (400, then 300)
        self.assertEqual(grouped[0]["flags"][0]["at"], 400.0)
        self.assertEqual(grouped[0]["flags"][1]["at"], 300.0)
        self.assertEqual(grouped[0]["flags"][1]["fight_id"], 103)
        self.assertIsNone(grouped[0]["flags"][0]["fight_id"])

        self.assertEqual(grouped[1]["account_id"], aid_a)
        self.assertEqual(grouped[1]["count"], 2)
        self.assertEqual(grouped[1]["unreviewed_count"], 1)
        self.assertEqual(grouped[1]["newest_at"], 200.0)
        self.assertEqual(grouped[1]["flags"][0]["at"], 200.0)
        self.assertEqual(grouped[1]["flags"][0]["fight_id"], 102)
        self.assertEqual(grouped[1]["flags"][1]["at"], 100.0)
        self.assertEqual(grouped[1]["flags"][1]["fight_id"], 101)

        self.assertEqual(grouped[2]["account_id"], aid_c)
        self.assertEqual(grouped[2]["count"], 1)
        self.assertEqual(grouped[2]["unreviewed_count"], 0)
        self.assertEqual(grouped[2]["newest_at"], 50.0)

    def test_admin_flags_filter_by_kind(self):
        """Flag queue filter by kind via method and HTTP endpoint."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        acc_a = self.store.register({"playerId": "filter_acc_a", "name": "AliceFilter"}, "127.0.0.1")
        acc_b = self.store.register({"playerId": "filter_acc_b", "name": "BobFilter"}, "127.0.0.1")
        aid_a = acc_a["playerId"]
        aid_b = acc_b["playerId"]

        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, ?, ?, ?, ?)",
                     (aid_a, "impossible_damage", '{"fight_id": 501}', 100.0, 0))
        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, ?, ?, ?, ?)",
                     (aid_a, "too_fast", '{"fight_id": 502}', 200.0, 0))
        self.store.q("INSERT INTO flags (account_id, kind, detail, at, reviewed) VALUES (?, ?, ?, ?, ?)",
                     (aid_b, "impossible_damage", '{"fight_id": 503}', 300.0, 0))

        # Filter by impossible_damage
        res1 = self.store.admin_flags(kind="impossible_damage")
        self.assertEqual(len(res1["flags"]), 2)
        for fl in res1["flags"]:
            self.assertEqual(fl["kind"], "impossible_damage")
        self.assertEqual(len(res1["grouped"]), 2)

        # Filter by too_fast
        res2 = self.store.admin_flags(kind="too_fast")
        self.assertEqual(len(res2["flags"]), 1)
        self.assertEqual(res2["flags"][0]["kind"], "too_fast")
        self.assertEqual(len(res2["grouped"]), 1)
        self.assertEqual(res2["grouped"][0]["account_id"], aid_a)

        # HTTP GET /admin/api/flags?kind=too_fast
        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = server.server_address[1]
        t_srv = threading.Thread(target=server.serve_forever, daemon=True)
        t_srv.start()
        try:
            conn = HTTPConnection("127.0.0.1", port)
            conn.request("GET", "/admin/api/flags?kind=too_fast")
            resp = conn.getresponse()
            self.assertEqual(resp.status, 200)
            data = json.loads(resp.read().decode())
            self.assertEqual(len(data["flags"]), 1)
            self.assertEqual(data["flags"][0]["kind"], "too_fast")
            self.assertEqual(data["flags"][0]["fight_id"], 502)
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_admin_suspicious_pairs(self):
        """Suspicious pairs: two accounts that fought each other >10 times in 7 days, in either direction, with counts and win split."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer
        from unittest.mock import patch

        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            acc_1 = self.store.register({"playerId": "pair_acc_1", "name": "TraderOne"}, "127.0.0.1")
            acc_2 = self.store.register({"playerId": "pair_acc_2", "name": "TraderTwo"}, "127.0.0.1")
            acc_3 = self.store.register({"playerId": "pair_acc_3", "name": "TraderThree"}, "127.0.0.1")
            aid1, aid2, aid3 = acc_1["playerId"], acc_2["playerId"], acc_3["playerId"]

            # Pair 1 & 2: fought 11 times in the last 7 days (6 times aid1 won, 5 times aid2 won)
            fight_ts = clock_t[0] - 2 * 86400.0
            for i in range(4):
                self.store.q("INSERT INTO fights (attacker, defender, started, ended, winner, status) VALUES (?, ?, ?, ?, ?, 'ok')",
                             (aid1, aid2, fight_ts, fight_ts + 30, aid1))
            for i in range(3):
                self.store.q("INSERT INTO fights (attacker, defender, started, ended, winner, status) VALUES (?, ?, ?, ?, ?, 'ok')",
                             (aid1, aid2, fight_ts, fight_ts + 30, aid2))
            for i in range(2):
                self.store.q("INSERT INTO fights (attacker, defender, started, ended, winner, status) VALUES (?, ?, ?, ?, ?, 'ok')",
                             (aid2, aid1, fight_ts, fight_ts + 30, aid1))
            for i in range(2):
                self.store.q("INSERT INTO fights (attacker, defender, started, ended, winner, status) VALUES (?, ?, ?, ?, ?, 'ok')",
                             (aid2, aid1, fight_ts, fight_ts + 30, aid2))

            # Pair 1 & 3: fought exactly 10 times in the last 7 days (threshold check: must be >10, so 10 is NOT included)
            for i in range(10):
                self.store.q("INSERT INTO fights (attacker, defender, started, ended, winner, status) VALUES (?, ?, ?, ?, ?, 'ok')",
                             (aid1, aid3, fight_ts, fight_ts + 30, aid1))

            # Pair 2 & 3: fought 15 times, but 9 days ago (outside 7-day window -> NOT included)
            old_ts = clock_t[0] - 9 * 86400.0
            for i in range(15):
                self.store.q("INSERT INTO fights (attacker, defender, started, ended, winner, status) VALUES (?, ?, ?, ?, ?, 'ok')",
                             (aid2, aid3, old_ts, old_ts + 30, aid2))

            res = self.store.admin_suspicious_pairs(days=7, threshold=10, t=clock_t[0])
            self.assertTrue(res["ok"])
            self.assertEqual(len(res["pairs"]), 1)

            pair = res["pairs"][0]
            self.assertEqual(pair["total_fights"], 11)
            wins = {pair["account1"]["id"]: pair["account1"]["wins"], pair["account2"]["id"]: pair["account2"]["wins"]}
            self.assertEqual(wins[aid1], 6)
            self.assertEqual(wins[aid2], 5)
            self.assertIn("6", pair["win_split"])
            self.assertIn("5", pair["win_split"])

            # Test HTTP endpoint
            server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
            port = server.server_address[1]
            t_srv = threading.Thread(target=server.serve_forever, daemon=True)
            t_srv.start()
            try:
                conn = HTTPConnection("127.0.0.1", port)
                conn.request("GET", "/admin/api/suspicious-pairs?days=7")
                resp = conn.getresponse()
                self.assertEqual(resp.status, 200)
                data = json.loads(resp.read().decode())
                self.assertEqual(len(data["pairs"]), 1)
                self.assertEqual(data["pairs"][0]["total_fights"], 11)
            finally:
                conn.close()
                server.shutdown()
                server.server_close()

    def test_admin_new_account_bursts(self):
        """New-account bursts: aggregated counts per hour over 24h, flagged when above 3x 7-day hourly average; no IPs."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer
        from unittest.mock import patch

        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            t = clock_t[0]
            # Create 168 accounts spread evenly across the last 7 days (1 per hour)
            cur_h = (int(t) // 3600) * 3600
            for i in range(168):
                ts = cur_h - i * 3600 + 10
                self.store.q(
                    "INSERT INTO accounts (id, player_no, name, created, last_seen, status, rating) VALUES (?, ?, ?, ?, ?, 'ok', 1000.0)",
                    (f"acc_hist_{i}", 1000 + i, f"Player{i}", ts, ts),
                )

            # In the current hour, inject 6 additional accounts (burst)
            for j in range(6):
                ts_burst = cur_h + 100 + j
                self.store.q(
                    "INSERT INTO accounts (id, player_no, name, created, last_seen, status, rating) VALUES (?, ?, ?, ?, ?, 'ok', 1000.0)",
                    (f"acc_burst_{j}", 2000 + j, f"BurstPlayer{j}", ts_burst, ts_burst),
                )

            res = self.store.admin_account_bursts(t=t)
            self.assertTrue(res["ok"])
            self.assertEqual(len(res["hours"]), 24)

            # 7-day average: (168 + 6) / 168.0 = 174 / 168.0 = 1.0357
            # 3x threshold: ~3.107
            self.assertGreater(res["threshold"], 3.0)
            self.assertLess(res["threshold"], 3.5)

            # Current hour has 1 (from loop) + 6 (from burst) = 7 accounts > threshold
            burst_hour = res["hours"][0]
            self.assertEqual(burst_hour["count"], 7)
            self.assertTrue(burst_hour["flagged"])

            self.assertEqual(len(res["bursts"]), 1)
            self.assertEqual(res["bursts"][0]["count"], 7)

            # Privacy rule: NEVER show or store IPs
            res_str = json.dumps(res)
            self.assertNotIn("ip", res_str.lower())
            self.assertNotIn("127.0.0.1", res_str)

            # Test HTTP endpoint
            server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
            port = server.server_address[1]
            t_srv = threading.Thread(target=server.serve_forever, daemon=True)
            t_srv.start()
            try:
                conn = HTTPConnection("127.0.0.1", port)
                conn.request("GET", "/admin/api/bursts")
                resp = conn.getresponse()
                self.assertEqual(resp.status, 200)
                data = json.loads(resp.read().decode())
                self.assertEqual(len(data["hours"]), 24)
                self.assertEqual(len(data["bursts"]), 1)
                self.assertNotIn("ip", json.dumps(data).lower())
            finally:
                conn.close()
                server.shutdown()
                server.server_close()

    def test_admin_bulk_void_and_rating_sum_invariant(self):
        """Bulk void voids all wins against others in last N days in one transaction with one admin_log, and SUM invariant holds for all."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer
        from unittest.mock import patch

        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_c = self.store.auth_device({"device": "aa" * 32})
            res_v1 = self.store.auth_device({"device": "bb" * 32})
            res_v2 = self.store.auth_device({"device": "cc" * 32})
            cid = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            vid1 = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]
            vid2 = self.store.q("SELECT id FROM accounts WHERE player_no=3").fetchone()["id"]

            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), vid1))
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), vid2))
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), cid))

            # Fight 1: C attacks V1, C wins
            f1 = self.store.fight_start_v2({"defender": vid1}, auth=f"Bearer {res_c['token']}")
            clock_t[0] += 30.0
            self.store.fight_end_v2({"fight_id": f1["fight_id"], "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_c['token']}")
            fid1 = f1["fight_id"]

            # Fight 2: C attacks V2, C wins
            clock_t[0] += 30.0
            f2 = self.store.fight_start_v2({"defender": vid2}, auth=f"Bearer {res_c['token']}")
            clock_t[0] += 30.0
            self.store.fight_end_v2({"fight_id": f2["fight_id"], "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_c['token']}")
            fid2 = f2["fight_id"]

            # Fight 3: V1 attacks C, V1 wins (C loses, so this is NOT a win of C against others)
            clock_t[0] += 30.0
            f3 = self.store.fight_start_v2({"defender": cid}, auth=f"Bearer {res_v1['token']}")
            clock_t[0] += 30.0
            self.store.fight_end_v2({"fight_id": f3["fight_id"], "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_v1['token']}")
            fid3 = f3["fight_id"]

            # Fight 4: C attacks V1, C wins
            clock_t[0] += 30.0
            f4 = self.store.fight_start_v2({"defender": vid1}, auth=f"Bearer {res_c['token']}")
            clock_t[0] += 30.0
            self.store.fight_end_v2({"fight_id": f4["fight_id"], "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_c['token']}")
            fid4 = f4["fight_id"]

            # Pre-void Fight 1 individually
            clock_t[0] += 10.0
            self.store.admin_void_fight({"fight_id": fid1})
            self.assertEqual(self.store.q("SELECT status FROM fights WHERE id=?", (fid1,)).fetchone()["status"], "voided")

            # Check SUM invariant before bulk void
            for pid in (cid, vid1, vid2):
                acc_r = self.store.q("SELECT rating FROM accounts WHERE id=?", (pid,)).fetchone()["rating"]
                sum_r = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (pid,)).fetchone()[0]
                self.assertAlmostEqual(acc_r, sum_r, places=5)

            # Perform Bulk Void for cheater C: should skip fid1 (already voided), skip fid3 (not C's win), void fid2 and fid4!
            clock_t[0] += 10.0
            res_bulk = self.store.admin_bulk_void({"account_id": cid, "days": 7}, admin="admin_bulk")
            self.assertTrue(res_bulk["ok"])
            self.assertEqual(res_bulk["count"], 2)
            self.assertEqual(res_bulk["voided_fights"], [fid2, fid4])

            # Check that fights 2 and 4 are now voided
            self.assertEqual(self.store.q("SELECT status FROM fights WHERE id=?", (fid2,)).fetchone()["status"], "voided")
            self.assertEqual(self.store.q("SELECT status FROM fights WHERE id=?", (fid4,)).fetchone()["status"], "voided")
            # Fight 3 is still ok
            self.assertEqual(self.store.q("SELECT status FROM fights WHERE id=?", (fid3,)).fetchone()["status"], "ok")

            # Verify ONE admin_log row for bulk_void
            bulk_logs = self.store.q("SELECT * FROM admin_log WHERE action='bulk_void'").fetchall()
            self.assertEqual(len(bulk_logs), 1)
            self.assertEqual(bulk_logs[0]["admin"], "admin_bulk")
            detail = json.loads(bulk_logs[0]["detail"])
            self.assertEqual(detail["fight_ids"], [fid2, fid4])

            # CRITICAL: Verify SUM(after - before) == rating invariant holds for EVERY player!
            for pid in (cid, vid1, vid2):
                acc_r = self.store.q("SELECT rating FROM accounts WHERE id=?", (pid,)).fetchone()["rating"]
                sum_r = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (pid,)).fetchone()[0]
                self.assertAlmostEqual(acc_r, sum_r, places=5)

            # Test HTTP endpoint
            server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
            port = server.server_address[1]
            t_srv = threading.Thread(target=server.serve_forever, daemon=True)
            t_srv.start()
            try:
                conn = HTTPConnection("127.0.0.1", port)
                body = json.dumps({"account_id": cid, "days": 7}).encode()
                conn.request("POST", "/admin/api/fights/bulk-void", body, {"Content-Type": "application/json", "X-Admin": "1"})
                resp = conn.getresponse()
                self.assertEqual(resp.status, 200)
                data = json.loads(resp.read().decode())
                # All candidate fights already voided, so count is 0
                self.assertEqual(data["count"], 0)
            finally:
                conn.close()
                server.shutdown()
                server.server_close()

    def test_admin_delete_account_gdpr_and_invariants(self):
        """Delete account (GDPR): requires confirmation, deletes player's rows, preserves other player history & SUM invariant, logs without name."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer
        from unittest.mock import patch

        self.store = Store(self.db_path)
        clock_t = [1700000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            res_del = self.store.auth_device({"device": "dd" * 32})
            res_opp = self.store.auth_device({"device": "ee" * 32})
            del_id = self.store.q("SELECT id FROM accounts WHERE player_no=1").fetchone()["id"]
            opp_id = self.store.q("SELECT id FROM accounts WHERE player_no=2").fetchone()["id"]

            self.store.q("UPDATE accounts SET name='DeleteMeTarget' WHERE id=?", (del_id,))
            self.store.q("UPDATE players SET name='DeleteMeTarget' WHERE id=?", (del_id,))
            self.store.q("UPDATE accounts SET name='OpponentPlayer' WHERE id=?", (opp_id,))
            self.store.q("UPDATE players SET name='OpponentPlayer' WHERE id=?", (opp_id,))

            dojo = {"fighters": [{"productid": "f1", "characterInfo": {"cachedInfo": {"maxHp": 1000}}}]}
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), del_id))
            self.store.q("UPDATE accounts SET dojo=? WHERE id=?", (json.dumps(dojo), opp_id))

            # Add admin note, name history, ai row for Del
            self.store.admin_add_note({"account_id": del_id, "text": "Confidential note about DeleteMeTarget"})
            self.store.record_name_change(del_id, "DeleteMeTargetNew", t=clock_t[0])
            self.store.q("INSERT INTO ai (owner, fighter, blob, updated) VALUES (?, ?, ?, ?)", (del_id, "f1", "ai_blob", clock_t[0]))

            # Play fights between Del and Opp
            # Fight 1: Del attacks Opp, Del wins
            f1 = self.store.fight_start_v2({"defender": opp_id}, auth=f"Bearer {res_del['token']}")
            clock_t[0] += 30.0
            self.store.fight_end_v2({"fight_id": f1["fight_id"], "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_del['token']}")
            fid1 = f1["fight_id"]

            # Fight 2: Opp attacks Del, Opp wins
            clock_t[0] += 30.0
            f2 = self.store.fight_start_v2({"defender": del_id}, auth=f"Bearer {res_opp['token']}")
            clock_t[0] += 30.0
            self.store.fight_end_v2({"fight_id": f2["fight_id"], "win": True, "damage": 1000, "rounds": 1}, auth=f"Bearer {res_opp['token']}")
            fid2 = f2["fight_id"]

            del_player_no = self.store.q("SELECT player_no FROM accounts WHERE id=?", (del_id,)).fetchone()["player_no"]

            # 1. Rejection without confirmation or wrong player number
            with self.assertRaises(ApiError) as ctx:
                self.store.admin_delete_account({"account_id": del_id})
            self.assertEqual(ctx.exception.status, 400)

            with self.assertRaises(ApiError) as ctx:
                self.store.admin_delete_account({"account_id": del_id, "confirm_player_no": 99999})
            self.assertEqual(ctx.exception.status, 400)

            # 2. Deletion with correct confirmation
            clock_t[0] += 10.0
            res = self.store.admin_delete_account({"account_id": del_id, "confirm_player_no": del_player_no}, admin="admin_gdpr")
            self.assertTrue(res["ok"])

            # Verify Deleted player tables are purged
            self.assertIsNone(self.store.q("SELECT * FROM accounts WHERE id=?", (del_id,)).fetchone())
            self.assertIsNone(self.store.q("SELECT * FROM players WHERE id=?", (del_id,)).fetchone())
            self.assertEqual(self.store.q("SELECT COUNT(*) FROM devices WHERE account_id=?", (del_id,)).fetchone()[0], 0)
            self.assertEqual(self.store.q("SELECT COUNT(*) FROM sessions WHERE account_id=?", (del_id,)).fetchone()[0], 0)
            self.assertEqual(self.store.q("SELECT COUNT(*) FROM admin_notes WHERE account_id=?", (del_id,)).fetchone()[0], 0)
            self.assertEqual(self.store.q("SELECT COUNT(*) FROM name_history WHERE account_id=?", (del_id,)).fetchone()[0], 0)
            self.assertEqual(self.store.q("SELECT COUNT(*) FROM ai WHERE owner=?", (del_id,)).fetchone()[0], 0)
            # Own rating_events removed
            self.assertEqual(self.store.q("SELECT COUNT(*) FROM rating_events WHERE player=?", (del_id,)).fetchone()[0], 0)

            # 3. Opponent's records and fights remain INTACT
            opp_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (opp_id,)).fetchone()
            self.assertIsNotNone(opp_acc)
            self.assertEqual(opp_acc["name"], "OpponentPlayer")

            # Fights remain in DB
            fight1 = self.store.q("SELECT * FROM fights WHERE id=?", (fid1,)).fetchone()
            self.assertIsNotNone(fight1)
            # In fight 1, Del was attacker -> attacker_name is 'Deleted player', defender_name is OpponentPlayer
            self.assertEqual(fight1["attacker_name"], "Deleted player")
            self.assertEqual(fight1["defender_name"], "OpponentPlayer")

            fight2 = self.store.q("SELECT * FROM fights WHERE id=?", (fid2,)).fetchone()
            self.assertIsNotNone(fight2)
            # In fight 2, Del was defender -> defender_name is 'Deleted player', attacker_name is OpponentPlayer
            self.assertEqual(fight2["defender_name"], "Deleted player")
            self.assertEqual(fight2["attacker_name"], "OpponentPlayer")

            # CRITICAL: Opponent's SUM(after - before) over rating_events == Opponent's rating
            opp_rating = opp_acc["rating"]
            opp_sum = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (opp_id,)).fetchone()[0]
            self.assertAlmostEqual(opp_rating, opp_sum, places=5)

            # 4. admin_log entry written WITHOUT deleted player's name
            del_log = self.store.q("SELECT * FROM admin_log WHERE action='delete_account' AND target=?", (del_id,)).fetchone()
            self.assertIsNotNone(del_log)
            self.assertEqual(del_log["admin"], "admin_gdpr")
            log_detail = del_log["detail"]
            self.assertNotIn("DeleteMeTarget", log_detail)
            self.assertNotIn("DeleteMeTarget", del_log["target"])

    def test_admin_ui_moderation_queue_and_actions(self):
        """Admin HTML includes Moderation queue grouping, filters, suspicious pairs, bursts, bulk void, and GDPR delete."""
        import threading
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = server.server_address[1]
        t_srv = threading.Thread(target=server.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            conn.request("GET", "/admin")
            resp = conn.getresponse()
            self.assertEqual(resp.status, 200)
            html = resp.read().decode()

            # Flag queue & filtering
            self.assertIn("flagKindSelect", html)
            self.assertIn("flagsTableBody", html)
            self.assertIn("loadFlags", html)

            # Suspicious pairs
            self.assertIn("pairsTableBody", html)
            self.assertIn("loadSuspiciousPairs", html)
            self.assertIn("Suspicious Pairs", html)

            # Bursts
            self.assertIn("burstsTableBody", html)
            self.assertIn("burstsSummaryInfo", html)
            self.assertIn("loadBursts", html)

            # Bulk void and Delete account
            self.assertIn("promptBulkVoid", html)
            self.assertIn("promptDeleteAccount", html)
            self.assertIn("Delete Account (GDPR)", html)
            self.assertIn("Void All Wins (Bulk)", html)
        finally:
            conn.close()
            server.shutdown()
            server.server_close()

    def test_log_ring_buffer_capacity_levels_and_no_secrets(self):
        """Log ring buffer holds last 500 lines, routes to stderr/buffer, supports level filters, and never contains secrets/IPs/query params."""
        import server as server_mod
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        # 1. Capacity: pushing 520 lines keeps exactly the last 500
        for i in range(520):
            server_mod.log_server("info", f"test_line_{i}")
        self.assertEqual(len(server_mod.LOG_RING_BUFFER), 500)
        self.assertEqual(server_mod.LOG_RING_BUFFER[-1]["message"], "test_line_519")
        self.assertEqual(server_mod.LOG_RING_BUFFER[0]["message"], "test_line_20")

        # 2. Level filtering
        server_mod.log_server("info", "filter_info_test")
        server_mod.log_server("warn", "filter_warn_test")
        server_mod.log_server("error", "filter_error_test")

        self.store = Store(self.db_path)
        info_logs = self.store.get_logs(level="info")
        warn_logs = self.store.get_logs(level="warn")
        err_logs = self.store.get_logs(level="error")
        self.assertTrue(all(l["level"] == "info" for l in info_logs))
        self.assertTrue(all(l["level"] == "warn" for l in warn_logs))
        self.assertTrue(all(l["level"] == "error" for l in err_logs))
        self.assertIn("filter_info_test", [l["message"] for l in info_logs])
        self.assertIn("filter_warn_test", [l["message"] for l in warn_logs])
        self.assertIn("filter_error_test", [l["message"] for l in err_logs])

        # 3. Over-the-wire test: no secrets, no query strings, no tokens, no Authorization headers, no IPs in ring buffer
        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        secret_query_tok = "super_secret_query_token_123"
        secret_bearer_tok = "super_secret_bearer_token_456"
        secret_body_tok = "super_secret_body_token_789"

        try:
            conn = HTTPConnection("127.0.0.1", port)
            # Request with query param and Authorization header
            conn.request(
                "GET",
                f"/v2/me?secret_param={secret_query_tok}",
                headers={"Authorization": f"Bearer {secret_bearer_tok}"},
            )
            resp = conn.getresponse()
            resp.read()

            # Request with body containing secrets
            body_json = json.dumps({"token": secret_body_tok, "password": "hidden_password_abc"}).encode()
            conn.request("POST", "/v2/auth/recover", body_json, {"Content-Type": "application/json"})
            resp2 = conn.getresponse()
            resp2.read()

            # Fetch logs via admin endpoint
            conn.request("GET", "/admin/api/logs?level=warn", headers={"X-Admin": "1"})
            resp_logs = conn.getresponse()
            self.assertEqual(resp_logs.status, 200)
            logs_data = json.loads(resp_logs.read().decode())
            self.assertTrue(logs_data.get("ok"))
            self.assertIn("logs", logs_data)

            # Check that NONE of the secrets or query strings leaked into any log line in LOG_RING_BUFFER
            all_lines = [entry["message"] for entry in server_mod.LOG_RING_BUFFER]
            for line in all_lines:
                self.assertNotIn(secret_query_tok, line)
                self.assertNotIn(secret_bearer_tok, line)
                self.assertNotIn(secret_body_tok, line)
                self.assertNotIn("hidden_password_abc", line)
                self.assertNotIn("?secret_param=", line)
                self.assertNotIn("Authorization", line)
                self.assertNotIn("Bearer", line)
                # Verify that request log lines contain method, clean path, and status only
                if "/v2/me" in line:
                    self.assertTrue(line.startswith("GET /v2/me") or "error on /v2/me" in line)
                    self.assertNotIn("127.0.0.1", line)
        finally:
            conn.close()
            http_srv.shutdown()
            http_srv.server_close()

    def test_request_counters_and_health_block(self):
        """Request counters track requests, 4xx, and 5xx per minute over the last 60 minutes and display in health block."""
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        base_t = 1_800_000_000.0

        # Record requests at base_t (minute 16666)
        self.store.record_request(200, at=base_t)
        self.store.record_request(200, at=base_t)
        self.store.record_request(404, at=base_t)
        self.store.record_request(500, at=base_t)

        # Record requests at base_t + 120s (2 minutes later)
        self.store.record_request(200, at=base_t + 120)
        self.store.record_request(429, at=base_t + 120)

        # Inspect last 60 minutes at base_t + 120s
        counters = self.store.get_request_counters(at=base_t + 120)
        self.assertEqual(len(counters["minutes"]), 60)
        self.assertEqual(counters["total_requests"], 6)
        self.assertEqual(counters["total_4xx"], 2)  # 404, 429
        self.assertEqual(counters["total_5xx"], 1)  # 500
        self.assertEqual(counters["req_per_min"], 0.1)

        # Verify admin_dashboard health block contains these metrics
        orig_now = server.now
        try:
            server.now = lambda: base_t + 120
            dash = self.store.admin_dashboard()
            health = dash["health"]
            self.assertEqual(health["requests_60m"], 6)
            self.assertEqual(health["errors_4xx_60m"], 2)
            self.assertEqual(health["errors_5xx_60m"], 1)
            self.assertEqual(health["requests_per_min"], 0.1)
            self.assertIn("table_counts", health)
            self.assertIn("accounts", health["table_counts"])
            self.assertIn("fights", health["table_counts"])
        finally:
            server.now = orig_now

        # Over the wire: verify health tile elements exist and update
        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            # Make a health request
            conn.request("GET", "/v1/health")
            r1 = conn.getresponse()
            self.assertEqual(r1.status, 200)
            r1.read()

            # Make a 404 request
            conn.request("GET", "/nonexistent_route")
            r2 = conn.getresponse()
            self.assertEqual(r2.status, 404)
            r2.read()

            # Query dashboard API
            conn.request("GET", "/admin/api/dashboard")
            r_dash = conn.getresponse()
            self.assertEqual(r_dash.status, 200)
            data_dash = json.loads(r_dash.read().decode())
            self.assertIn("health", data_dash)
            self.assertGreaterEqual(data_dash["health"]["requests_60m"], 2)
            self.assertGreaterEqual(data_dash["health"]["errors_4xx_60m"], 1)

            # Query admin HTML and verify element IDs are present
            conn.request("GET", "/admin")
            r_html = conn.getresponse()
            html = r_html.read().decode()
            self.assertIn("tileHealthReqs", html)
            self.assertIn("tileHealthRpm", html)
            self.assertIn("tileHealth4xx", html)
            self.assertIn("tileHealth5xx", html)
        finally:
            conn.close()
            http_srv.shutdown()
            http_srv.server_close()

    def test_backup_create_outside_transaction_and_retention(self):
        """Backup creates a valid SQLite database outside request transaction, prunes to newest 14, and supports nightly backups."""
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        with tempfile.TemporaryDirectory() as tmp_dir:
            self.store = Store(self.db_path)
            self.store.backups_dir = tmp_dir

            # Add sample data
            self.store.register({"playerId": "backup_p1", "name": "BackupUser"}, ip="127.0.0.1")
            self.store.set_motd("Backup test announcement")

            # 1. Manual backup via Store method
            res = self.store.create_backup(admin="admin_tester")
            self.assertTrue(res["ok"])
            self.assertTrue(res["filename"].startswith("tekken-"))
            self.assertTrue(res["filename"].endswith(".db"))
            b_path = os.path.join(tmp_dir, res["filename"])
            self.assertTrue(os.path.exists(b_path))
            self.assertGreater(res["size"], 0)

            # Verify backup integrity: connect to backup file and check tables and rows
            b_conn = sqlite3.connect(b_path)
            try:
                b_conn.row_factory = sqlite3.Row
                acc_row = b_conn.execute("SELECT name FROM accounts WHERE name='BackupUser'").fetchone()
                self.assertIsNotNone(acc_row)
                motd_row = b_conn.execute("SELECT value FROM settings WHERE key='motd'").fetchone()
                self.assertIsNotNone(motd_row)
                self.assertEqual(motd_row["value"], "Backup test announcement")
            finally:
                b_conn.close()

            # Verify admin_log audit entry
            log_row = self.store.q("SELECT * FROM admin_log WHERE action='backup' AND admin='admin_tester'").fetchone()
            self.assertIsNotNone(log_row)
            self.assertIn(res["filename"], log_row["detail"])

            # 2. Retention test: create 16 dummy backups and ensure prune_backups keeps newest 14
            for i in range(16):
                fn = f"tekken-20261101-04{i:02d}.db"
                fp = os.path.join(tmp_dir, fn)
                with open(fp, "wb") as f:
                    f.write(b"SQLITE_DUMMY_BACKUP_CONTENT")
                mtime = 2_000_000 + i * 60
                os.utime(fp, (mtime, mtime))

            pruned = self.store.prune_backups(backup_dir=tmp_dir, keep=14)
            all_backups = [f for f in os.listdir(tmp_dir) if f.startswith("tekken-") and f.endswith(".db")]
            self.assertEqual(len(all_backups), 14)
            # Oldest 2 created in loop should have been pruned
            self.assertIn("tekken-20261101-0400.db", pruned)
            self.assertIn("tekken-20261101-0401.db", pruned)

            # 3. Nightly backup callable from tests
            res_nightly = self.store.nightly_backup(backup_dir=tmp_dir)
            self.assertTrue(res_nightly["ok"])
            log_nightly = self.store.q("SELECT * FROM admin_log WHERE action='backup' AND admin='nightly'").fetchone()
            self.assertIsNotNone(log_nightly)

            # 4. Over the wire: POST /admin/api/backup and GET /admin/api/backups
            http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
            port = http_srv.server_address[1]
            t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
            t_srv.start()

            try:
                conn = HTTPConnection("127.0.0.1", port)
                # POST /admin/api/backup with X-Admin: 1
                conn.request("POST", "/admin/api/backup", b"{}", {"Content-Type": "application/json", "X-Admin": "1"})
                r_post = conn.getresponse()
                self.assertEqual(r_post.status, 200)
                post_data = json.loads(r_post.read().decode())
                self.assertTrue(post_data.get("ok"))
                self.assertTrue(post_data.get("filename").startswith("tekken-"))

                # GET /admin/api/backups
                conn.request("GET", "/admin/api/backups", headers={"X-Admin": "1"})
                r_list = conn.getresponse()
                self.assertEqual(r_list.status, 200)
                list_data = json.loads(r_list.read().decode())
                self.assertTrue(list_data.get("ok"))
                backups = list_data.get("backups", [])
                self.assertGreaterEqual(len(backups), 1)
                self.assertIn("size", backups[0])
                self.assertIn("filename", backups[0])
            finally:
                conn.close()
                http_srv.shutdown()
                http_srv.server_close()

    def test_live_events_admin_set_and_public_list(self):
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        threading.Thread(target=http_srv.serve_forever, daemon=True).start()
        try:
            conn = HTTPConnection("127.0.0.1", port)
            conn.request("GET", "/v2/live-events")
            r = conn.getresponse()
            self.assertEqual(r.status, 200)
            self.assertEqual(json.loads(r.read().decode()), {"events": []})

            t = int(time.time())
            evs = [{"metadataId": 1600, "start": t - 60, "end": t + 3600},
                   {"metadataId": 1601, "start": t - 7200, "end": t - 3600, "location": ""}]
            hdr = {"Content-Type": "application/json", "X-Admin": "1"}
            conn.request("POST", "/admin/api/live-events", json.dumps({"events": evs}).encode(), hdr)
            r = conn.getresponse()
            self.assertEqual(r.status, 200)
            self.assertEqual(json.loads(r.read().decode())["events"][0]["location"], "featured")
            self.assertIsNotNone(self.store.q("SELECT 1 FROM admin_log WHERE action='live_events'").fetchone())

            conn.request("GET", "/v2/live-events")
            got = json.loads(conn.getresponse().read().decode())["events"]
            self.assertEqual([e["metadataId"] for e in got], [1600])   # ended event filtered out

            for bad in ({"events": "x"}, {"events": [{"metadataId": 1, "start": 5, "end": 5}]},
                        {"events": [{"metadataId": 1, "start": 1}]}):
                conn.request("POST", "/admin/api/live-events", json.dumps(bad).encode(), hdr)
                r = conn.getresponse()
                r.read()
                self.assertEqual(r.status, 400)
        finally:
            http_srv.shutdown()
            http_srv.server_close()
            self.store.close()

    def test_maintenance_mode_503_and_toggle(self):
        """When maintenance mode is active, /v2/fight/start and /v1/opponents return 503 while reads continue working."""
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            # Create a v2 account and v1 player
            dev_hash = "11" * 32
            auth_body = json.dumps({"device": dev_hash, "name": "FighterMaint"}).encode()
            conn.request("POST", "/v2/auth/device", auth_body, {"Content-Type": "application/json"})
            tok = json.loads(conn.getresponse().read().decode())["token"]

            # Initial state: maintenance is OFF
            self.assertFalse(self.store.is_maintenance())

            # 1. Toggle maintenance mode ON
            conn.request("POST", "/admin/api/maintenance", json.dumps({"enabled": True}).encode(), {"Content-Type": "application/json", "X-Admin": "1"})
            r_maint = conn.getresponse()
            self.assertEqual(r_maint.status, 200)
            data_maint = json.loads(r_maint.read().decode())
            self.assertTrue(data_maint.get("maintenance"))
            self.assertTrue(self.store.is_maintenance())

            # Verify admin_log audit entry
            log_maint = self.store.q("SELECT * FROM admin_log WHERE action='maintenance' ORDER BY id DESC LIMIT 1").fetchone()
            self.assertIsNotNone(log_maint)
            self.assertIn('"enabled": true', log_maint["detail"])

            # 2. /v2/fight/start returns 503 {"error":"maintenance"}
            f_body = json.dumps({"defender": "dummy_defender"}).encode()
            conn.request("POST", "/v2/fight/start", f_body, {"Content-Type": "application/json", "Authorization": f"Bearer {tok}"})
            r_fs = conn.getresponse()
            self.assertEqual(r_fs.status, 503)
            err_data = json.loads(r_fs.read().decode())
            self.assertEqual(err_data.get("error"), "maintenance")

            # 3. /v1/opponents returns 503 {"error":"maintenance"}
            conn.request("POST", "/v1/opponents", b"{}", {"Content-Type": "application/json"})
            r_opp = conn.getresponse()
            self.assertEqual(r_opp.status, 503)
            err_opp = json.loads(r_opp.read().decode())
            self.assertEqual(err_opp.get("error"), "maintenance")

            # 4. Reads keep working: /v2/me, /v1/health, /v2/leaderboard
            conn.request("GET", "/v2/me", headers={"Authorization": f"Bearer {tok}"})
            r_me = conn.getresponse()
            self.assertEqual(r_me.status, 200)
            r_me.read()

            conn.request("GET", "/v1/health")
            r_hlth = conn.getresponse()
            self.assertEqual(r_hlth.status, 200)
            r_hlth.read()

            conn.request("POST", "/v2/leaderboard", b"{}", {"Content-Type": "application/json", "Authorization": f"Bearer {tok}"})
            r_lb = conn.getresponse()
            self.assertEqual(r_lb.status, 200)
            r_lb.read()

            # 5. Toggle maintenance mode OFF
            conn.request("POST", "/admin/api/maintenance", json.dumps({"enabled": False}).encode(), {"Content-Type": "application/json", "X-Admin": "1"})
            r_off = conn.getresponse()
            self.assertEqual(r_off.status, 200)
            self.assertFalse(json.loads(r_off.read().decode()).get("maintenance"))
            self.assertFalse(self.store.is_maintenance())

            # /v2/fight/start no longer blocked by 503 (missing defender yields 400, not 503)
            conn.request("POST", "/v2/fight/start", b"{}", {"Content-Type": "application/json", "Authorization": f"Bearer {tok}"})
            r_fs2 = conn.getresponse()
            self.assertNotEqual(r_fs2.status, 503)
            r_fs2.read()
        finally:
            conn.close()
            http_srv.shutdown()
            http_srv.server_close()

    def test_motd_announcement_in_me_v2(self):
        """MOTD announcement is stored in settings, audited in admin_log, and returned in /v2/me."""
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            dev_hash = "22" * 32
            auth_body = json.dumps({"device": dev_hash, "name": "MotdFighter"}).encode()
            conn.request("POST", "/v2/auth/device", auth_body, {"Content-Type": "application/json"})
            tok = json.loads(conn.getresponse().read().decode())["token"]

            # Initially MOTD is empty
            conn.request("GET", "/v2/me", headers={"Authorization": f"Bearer {tok}"})
            me1 = json.loads(conn.getresponse().read().decode())
            self.assertEqual(me1.get("motd"), "")

            # Set MOTD via POST /admin/api/motd
            announcement_text = "Welcome to Tekken Server! Maintenance scheduled for tonight."
            conn.request(
                "POST",
                "/admin/api/motd",
                json.dumps({"motd": announcement_text}).encode(),
                {"Content-Type": "application/json", "X-Admin": "1"},
            )
            r_motd = conn.getresponse()
            self.assertEqual(r_motd.status, 200)
            res_motd = json.loads(r_motd.read().decode())
            self.assertEqual(res_motd.get("motd"), announcement_text)

            # Verify admin_log entry
            log_motd = self.store.q("SELECT * FROM admin_log WHERE action='motd' ORDER BY id DESC LIMIT 1").fetchone()
            self.assertIsNotNone(log_motd)
            self.assertIn("Maintenance scheduled", log_motd["detail"])

            # /v2/me returns the MOTD
            conn.request("GET", "/v2/me", headers={"Authorization": f"Bearer {tok}"})
            me2 = json.loads(conn.getresponse().read().decode())
            self.assertEqual(me2.get("motd"), announcement_text)

            # Update via POST /admin/api/announcement alias
            conn.request(
                "POST",
                "/admin/api/announcement",
                json.dumps({"announcement": "New season has started!"}).encode(),
                {"Content-Type": "application/json", "X-Admin": "1"},
            )
            r_ann = conn.getresponse()
            self.assertEqual(r_ann.status, 200)
            r_ann.read()

            conn.request("GET", "/v2/me", headers={"Authorization": f"Bearer {tok}"})
            me3 = json.loads(conn.getresponse().read().decode())
            self.assertEqual(me3.get("motd"), "New season has started!")
        finally:
            conn.close()
            http_srv.shutdown()
            http_srv.server_close()

    def test_settings_view_and_admin_ui_ops_page(self):
        """Admin settings API returns the 8 limits and the admin HTML contains all operations components."""
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            # 1. GET /admin/api/settings returns all 8 required limits
            conn.request("GET", "/admin/api/settings", headers={"X-Admin": "1"})
            r_sett = conn.getresponse()
            self.assertEqual(r_sett.status, 200)
            sett_data = json.loads(r_sett.read().decode())
            self.assertTrue(sett_data.get("ok"))
            limits = sett_data.get("limits", {})
            self.assertEqual(limits.get("RATE_PER_MIN"), 120)
            self.assertEqual(limits.get("REGISTER_PER_HOUR"), 10)
            self.assertEqual(limits.get("NEW_ACCOUNTS_PER_DAY"), 3)
            self.assertEqual(limits.get("MAX_DAILY_FIGHTS"), 30)
            self.assertEqual(limits.get("DEFENDER_DAILY_LOSS_CAP"), 100.0)
            self.assertEqual(limits.get("MIN_ROUND_S"), 12)
            self.assertEqual(limits.get("FIGHT_EXPIRY_S"), 900)
            self.assertEqual(limits.get("SESSION_TTL_S"), 7776000)

            # 2. GET /admin HTML page inspection
            conn.request("GET", "/admin")
            r_html = conn.getresponse()
            self.assertEqual(r_html.status, 200)
            html = r_html.read().decode()

            # Navigation tabs
            self.assertIn("tabBtnDashboard", html)
            self.assertIn("tabBtnOps", html)
            self.assertIn("tabBtnLogs", html)
            self.assertIn("switchTab", html)

            # Operations tab components
            self.assertIn("viewOps", html)
            self.assertIn("maintStatusBadge", html)
            self.assertIn("maintToggleBtn", html)
            self.assertIn("toggleMaintenance", html)
            self.assertIn("motdInput", html)
            self.assertIn("saveMotd", html)
            self.assertIn("backupsTableBody", html)
            self.assertIn("triggerBackup", html)
            self.assertIn("Safe Database Restore Procedure", html)
            self.assertIn("settingsTableBody", html)
            self.assertIn("lim_RATE_PER_MIN", html)
            self.assertIn("lim_SESSION_TTL_S", html)

            # Logs tab components
            self.assertIn("viewLogs", html)
            self.assertIn("logLevelSelect", html)
            self.assertIn("logsTableBody", html)
            self.assertIn("loadLogs", html)

            # Restore is NOT a button: verify no restore button in HTML
            self.assertNotIn('onclick="restoreBackup', html)
            self.assertNotIn('onclick="restore(', html)
            self.assertNotIn('>Restore Backup<', html)
        finally:
            conn.close()
            http_srv.shutdown()
            http_srv.server_close()


class TestAdminLogin(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.NamedTemporaryFile(delete=False, suffix=".db")
        self.tmp.close()
        self.db_path = self.tmp.name
        self.store = None

    def tearDown(self):
        import shutil
        if self.store is not None:
            self.store.db.close()
            self.store = None
        for path in (self.db_path, f"{self.db_path}-wal", f"{self.db_path}-shm"):
            if os.path.exists(path):
                try:
                    os.remove(path)
                except OSError:
                    pass
        logs_dir = os.path.join(os.path.dirname(self.db_path), "vs_logs")
        if os.path.isdir(logs_dir):
            shutil.rmtree(logs_dir, ignore_errors=True)

    def test_scrypt_round_trip(self):
        """Scrypt produces 16-byte random salt, 64-byte hash (n=2**14, r=8, p=1), verifies with constant-time compare."""
        self.store = Store(self.db_path)
        password = "P@ssw0rd_Tekken_2026!"
        pw_hash, salt = hash_admin_password(password)

        self.assertIsInstance(salt, bytes)
        self.assertEqual(len(salt), 16)
        self.assertIsInstance(pw_hash, bytes)
        self.assertEqual(len(pw_hash), 64)

        # Verification succeeds with correct password
        self.assertTrue(verify_admin_password(password, pw_hash, salt))
        # Fails with wrong password
        self.assertFalse(verify_admin_password("WrongPassword123", pw_hash, salt))
        self.assertFalse(verify_admin_password("", pw_hash, salt))

        # Salt randomness: two hashes of same password produce different salts & hashes
        pw_hash2, salt2 = hash_admin_password(password)
        self.assertNotEqual(salt, salt2)
        self.assertNotEqual(pw_hash, pw_hash2)

        # Store database round-trip via add_admin and admin_login
        res_add = self.store.add_admin("jin", password)
        self.assertTrue(res_add.get("ok"))
        self.assertEqual(self.store.admin_count(), 1)

        row = self.store.q("SELECT * FROM admins WHERE name='jin'").fetchone()
        self.assertIsNotNone(row)
        self.assertEqual(row["name"], "jin")
        self.assertEqual(row["failed_count"], 0)
        self.assertIsNone(row["locked_until"])
        self.assertIsNone(row["last_login"])

        # Login with correct password succeeds
        res_login = self.store.admin_login("jin", password)
        self.assertTrue(res_login.get("ok"))
        self.assertEqual(res_login.get("admin"), "jin")
        self.assertTrue(len(res_login.get("token")) >= 32)

        # last_login updated
        row_after = self.store.q("SELECT * FROM admins WHERE name='jin'").fetchone()
        self.assertIsNotNone(row_after["last_login"])

    def test_lockout_and_unlock_after_15_min_fake_clock(self):
        """5 failed logins lock admin for 15 min; generic error on all failures; unlocks after 15 min."""
        self.store = Store(self.db_path)
        self.store.add_admin("jin", "supersecret")

        clock_t = [1000000.0]
        with patch("server.now", side_effect=lambda: clock_t[0]):
            # 1 to 4 failed attempts: failed_count increments, locked_until remains None
            for attempt in range(1, 5):
                with self.assertRaises(ApiError) as ctx:
                    self.store.admin_login("jin", "wrongpass")
                self.assertEqual(ctx.exception.status, 401)
                self.assertEqual(ctx.exception.message, "invalid login")
                self.assertTrue(ctx.exception.keep)
                self.store.db.commit()

                row = self.store.q("SELECT * FROM admins WHERE name='jin'").fetchone()
                self.assertEqual(row["failed_count"], attempt)
                self.assertIsNone(row["locked_until"])

            # 5th failed attempt: triggers lockout
            with self.assertRaises(ApiError) as ctx:
                self.store.admin_login("jin", "wrongpass")
            self.assertEqual(ctx.exception.status, 401)
            self.assertEqual(ctx.exception.message, "invalid login")
            self.assertTrue(ctx.exception.keep)
            self.store.db.commit()

            row = self.store.q("SELECT * FROM admins WHERE name='jin'").fetchone()
            self.assertEqual(row["failed_count"], 5)
            expected_lock_until = clock_t[0] + 15 * 60
            self.assertEqual(row["locked_until"], expected_lock_until)

            # 6th attempt with CORRECT password: still locked (generic 'invalid login' error, no user enumeration)
            with self.assertRaises(ApiError) as ctx:
                self.store.admin_login("jin", "supersecret")
            self.assertEqual(ctx.exception.status, 401)
            self.assertEqual(ctx.exception.message, "invalid login")

            # Advance clock by 14 minutes: still locked
            clock_t[0] += 14 * 60
            with self.assertRaises(ApiError) as ctx:
                self.store.admin_login("jin", "supersecret")
            self.assertEqual(ctx.exception.status, 401)
            self.assertEqual(ctx.exception.message, "invalid login")

            # Advance clock past 15 minutes (lockout expired)
            clock_t[0] += 61  # 15m 1s total
            res = self.store.admin_login("jin", "supersecret")
            self.assertTrue(res.get("ok"))
            self.assertEqual(res.get("admin"), "jin")

            # failed_count and locked_until are reset
            row = self.store.q("SELECT * FROM admins WHERE name='jin'").fetchone()
            self.assertEqual(row["failed_count"], 0)
            self.assertIsNone(row["locked_until"])

            # Nonexistent user attempt returns identical generic error
            with self.assertRaises(ApiError) as ctx:
                self.store.admin_login("nonexistent_user", "somepassword")
            self.assertEqual(ctx.exception.status, 401)
            self.assertEqual(ctx.exception.message, "invalid login")

    def test_cookie_flags_http_and_https(self):
        """Cookie has admin_session=<token>; HttpOnly; SameSite=Strict; Path=/admin; and Secure over HTTPS."""
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        self.store.add_admin("jin", "adminpassword")

        # 1. Normal HTTP server: no Secure flag
        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)
            body = json.dumps({"name": "jin", "password": "adminpassword"}).encode()
            conn.request("POST", "/admin/api/login", body, {"Content-Type": "application/json"})
            resp = conn.getresponse()
            self.assertEqual(resp.status, 200)
            cookie_header = resp.getheader("Set-Cookie")
            resp.read()
            self.assertIsNotNone(cookie_header)
            self.assertIn("admin_session=", cookie_header)
            self.assertIn("HttpOnly", cookie_header)
            self.assertIn("SameSite=Strict", cookie_header)
            self.assertIn("Path=/admin", cookie_header)
            self.assertNotIn("Secure", cookie_header)
        finally:
            conn.close()
            http_srv.shutdown()
            http_srv.server_close()

        # 2. HTTPS / secure flag server: has Secure flag
        HandlerCls = make_handler(self.store, False)
        HandlerCls.is_secure = True
        https_srv = ThreadingHTTPServer(("127.0.0.1", 0), HandlerCls)
        port2 = https_srv.server_address[1]
        t_srv2 = threading.Thread(target=https_srv.serve_forever, daemon=True)
        t_srv2.start()

        try:
            conn2 = HTTPConnection("127.0.0.1", port2)
            body = json.dumps({"name": "jin", "password": "adminpassword"}).encode()
            conn2.request("POST", "/admin/api/login", body, {"Content-Type": "application/json"})
            resp2 = conn2.getresponse()
            self.assertEqual(resp2.status, 200)
            cookie_header2 = resp2.getheader("Set-Cookie")
            resp2.read()
            self.assertIsNotNone(cookie_header2)
            self.assertIn("admin_session=", cookie_header2)
            self.assertIn("HttpOnly", cookie_header2)
            self.assertIn("SameSite=Strict", cookie_header2)
            self.assertIn("Path=/admin", cookie_header2)
            self.assertIn("Secure", cookie_header2)
        finally:
            conn2.close()
            https_srv.shutdown()
            https_srv.server_close()

    def test_session_expiry(self):
        """Admin sessions expire after 12 hours (fake clock); expired sessions are rejected and pruned."""
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        self.store.add_admin("jin", "testpass")

        clock_t = [2000000.0]
        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            with patch("server.now", side_effect=lambda: clock_t[0]):
                conn = HTTPConnection("127.0.0.1", port)
                # Log in
                body = json.dumps({"name": "jin", "password": "testpass"}).encode()
                conn.request("POST", "/admin/api/login", body, {"Content-Type": "application/json"})
                resp = conn.getresponse()
                self.assertEqual(resp.status, 200)
                cookie_hdr = resp.getheader("Set-Cookie")
                cookie_val = [c.strip() for c in cookie_hdr.split(";") if c.strip().startswith("admin_session=")][0]
                resp.read()

                # Session is valid at t=2000000
                conn.request("GET", "/admin/api/dashboard", headers={"Cookie": cookie_val})
                r1 = conn.getresponse()
                self.assertEqual(r1.status, 200)
                r1.read()

                # Advance clock by 11 hours (11 * 3600 = 39600s): still valid
                clock_t[0] += 11 * 3600
                conn.request("GET", "/admin/api/dashboard", headers={"Cookie": cookie_val})
                r2 = conn.getresponse()
                self.assertEqual(r2.status, 200)
                r2.read()

                # Advance clock past 12 hours (+1h and 1s, total > 12h): expired!
                clock_t[0] += 3601
                conn.request("GET", "/admin/api/dashboard", headers={"Cookie": cookie_val})
                r3 = conn.getresponse()
                self.assertEqual(r3.status, 401)
                r3.read()

                # Session row was pruned from admin_sessions
                self.assertEqual(len(self.store.q("SELECT * FROM admin_sessions").fetchall()), 0)
        finally:
            conn.close()
            http_srv.shutdown()
            http_srv.server_close()

    def test_empty_admins_fallback(self):
        """When admins table is empty, /admin works without session; once an admin exists, session is required."""
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        self.assertEqual(self.store.admin_count(), 0)

        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)

            # 1. Empty admins: GET /admin serves HTML without any session
            conn.request("GET", "/admin")
            r_html = conn.getresponse()
            self.assertEqual(r_html.status, 200)
            self.assertIn("Tekken Dojo Admin", r_html.read().decode())

            # 2. Empty admins: GET /admin/api/dashboard succeeds without session
            conn.request("GET", "/admin/api/dashboard")
            r_dash = conn.getresponse()
            self.assertEqual(r_dash.status, 200)
            r_dash.read()

            # 3. Empty admins: POST /admin/api/motd succeeds with X-Admin: 1
            conn.request("POST", "/admin/api/motd", json.dumps({"motd": "test"}).encode(), {"Content-Type": "application/json", "X-Admin": "1"})
            r_motd = conn.getresponse()
            self.assertEqual(r_motd.status, 200)
            r_motd.read()

            # 4. Now add an admin: Jin
            self.store.add_admin("jin", "pass123")
            self.assertEqual(self.store.admin_count(), 1)

            # 5. GET /admin/api/dashboard without session cookie now returns 401
            conn.request("GET", "/admin/api/dashboard")
            r_dash_unauth = conn.getresponse()
            self.assertEqual(r_dash_unauth.status, 401)
            r_dash_unauth.read()

            # 6. POST /admin/api/motd without session cookie returns 401
            conn.request("POST", "/admin/api/motd", json.dumps({"motd": "new"}).encode(), {"Content-Type": "application/json", "X-Admin": "1"})
            r_motd_unauth = conn.getresponse()
            self.assertEqual(r_motd_unauth.status, 401)
            r_motd_unauth.read()

            # 7. GET /admin without session cookie returns 401 (or 302 with text/html Accept)
            conn.request("GET", "/admin")
            r_admin_unauth = conn.getresponse()
            self.assertEqual(r_admin_unauth.status, 401)
            r_admin_unauth.read()

            conn.request("GET", "/admin", headers={"Accept": "text/html,application/xhtml+xml"})
            r_admin_redir = conn.getresponse()
            self.assertEqual(r_admin_redir.status, 302)
            self.assertEqual(r_admin_redir.getheader("Location"), "/admin/login")
            r_admin_redir.read()

            # 8. GET /admin/login is exempt from session requirement
            conn.request("GET", "/admin/login")
            r_login = conn.getresponse()
            self.assertEqual(r_login.status, 200)
            self.assertIn("Admin Login", r_login.read().decode())

            # 9. Log in as Jin and verify access restored with cookie
            conn.request("POST", "/admin/api/login", json.dumps({"name": "jin", "password": "pass123"}).encode(), {"Content-Type": "application/json"})
            r_li = conn.getresponse()
            self.assertEqual(r_li.status, 200)
            cookie_hdr = r_li.getheader("Set-Cookie")
            cookie_val = [c.strip() for c in cookie_hdr.split(";") if c.strip().startswith("admin_session=")][0]
            r_li.read()

            conn.request("GET", "/admin/api/dashboard", headers={"Cookie": cookie_val})
            r_dash_auth = conn.getresponse()
            self.assertEqual(r_dash_auth.status, 200)
            r_dash_auth.read()

            conn.request("GET", "/admin", headers={"Cookie": cookie_val})
            r_admin_auth = conn.getresponse()
            self.assertEqual(r_admin_auth.status, 200)
            r_admin_auth.read()

            # 10. Remove Jin: admins table is empty again; fallback reactivates
            self.store.remove_admin("jin")
            self.assertEqual(self.store.admin_count(), 0)

            conn.request("GET", "/admin/api/dashboard")
            r_dash_fb = conn.getresponse()
            self.assertEqual(r_dash_fb.status, 200)
            r_dash_fb.read()
        finally:
            conn.close()
            http_srv.shutdown()
            http_srv.server_close()

    def test_admin_log_name(self):
        """admin_log.admin records logged-in name instead of 'local' when authenticated."""
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)

            # 1. When admins table is empty, admin_log records 'local'
            conn.request("POST", "/admin/api/motd", json.dumps({"motd": "Local message"}).encode(), {"Content-Type": "application/json", "X-Admin": "1"})
            r1 = conn.getresponse()
            self.assertEqual(r1.status, 200)
            r1.read()

            log1 = self.store.q("SELECT * FROM admin_log ORDER BY id DESC LIMIT 1").fetchone()
            self.assertIsNotNone(log1)
            self.assertEqual(log1["admin"], "local")

            # 2. Add admin Jin and log in
            self.store.add_admin("jin", "jinpwd")
            conn.request("POST", "/admin/api/login", json.dumps({"name": "jin", "password": "jinpwd"}).encode(), {"Content-Type": "application/json"})
            r_jin = conn.getresponse()
            self.assertEqual(r_jin.status, 200)
            c_jin = [c.strip() for c in r_jin.getheader("Set-Cookie").split(";") if c.strip().startswith("admin_session=")][0]
            r_jin.read()

            conn.request(
                "POST",
                "/admin/api/motd",
                json.dumps({"motd": "Jin message"}).encode(),
                {"Content-Type": "application/json", "X-Admin": "1", "Cookie": c_jin},
            )
            r2 = conn.getresponse()
            self.assertEqual(r2.status, 200)
            r2.read()

            log2 = self.store.q("SELECT * FROM admin_log ORDER BY id DESC LIMIT 1").fetchone()
            self.assertIsNotNone(log2)
            self.assertEqual(log2["admin"], "jin")

            # 3. Add admin Alice and log in
            self.store.add_admin("alice", "alicepwd")
            conn.request("POST", "/admin/api/login", json.dumps({"name": "alice", "password": "alicepwd"}).encode(), {"Content-Type": "application/json"})
            r_alice = conn.getresponse()
            self.assertEqual(r_alice.status, 200)
            c_alice = [c.strip() for c in r_alice.getheader("Set-Cookie").split(";") if c.strip().startswith("admin_session=")][0]
            r_alice.read()

            conn.request(
                "POST",
                "/admin/api/maintenance",
                json.dumps({"enabled": True}).encode(),
                {"Content-Type": "application/json", "X-Admin": "1", "Cookie": c_alice},
            )
            r3 = conn.getresponse()
            self.assertEqual(r3.status, 200)
            r3.read()

            log3 = self.store.q("SELECT * FROM admin_log ORDER BY id DESC LIMIT 1").fetchone()
            self.assertIsNotNone(log3)
            self.assertEqual(log3["admin"], "alice")
            self.assertEqual(log3["action"], "maintenance")
        finally:
            conn.close()
            http_srv.shutdown()
            http_srv.server_close()

    def test_admin_remote_rules(self):
        """Server refuses to start with --admin-remote when no admins exist; when active, proxy/ip checks skipped and session required."""
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        self.assertEqual(self.store.admin_count(), 0)

        # 1. Refusal to start with --admin-remote when no admins exist
        with self.assertRaises(RuntimeError) as ctx:
            make_handler(self.store, False, admin_remote=True)
        self.assertIn("no admins exist", str(ctx.exception))

        # CLI main refuses to start with --admin-remote
        with patch("sys.argv", ["server.py", "--db", self.db_path, "--admin-remote"]):
            with self.assertRaises(SystemExit) as cm:
                server.main()
            self.assertEqual(cm.exception.code, 1)

        # 2. Add an admin: Jin
        self.store.add_admin("jin", "remotepass")

        # Now make_handler with admin_remote=True succeeds
        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False, admin_remote=True))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)

            # Proxy header check is SKIPPED (does NOT get 404)
            # Without session cookie, gets 401 (NOT 404) because session is ALWAYS required with --admin-remote
            conn.request("GET", "/admin/api/dashboard", headers={"X-Forwarded-For": "203.0.113.195"})
            resp_proxy = conn.getresponse()
            self.assertEqual(resp_proxy.status, 401)
            resp_proxy.read()

            # Even without proxy headers, session is ALWAYS required (no empty-admins fallback)
            conn.request("GET", "/admin/api/dashboard")
            resp_nosess = conn.getresponse()
            self.assertEqual(resp_nosess.status, 401)
            resp_nosess.read()

            # Log in over remote
            conn.request(
                "POST",
                "/admin/api/login",
                json.dumps({"name": "jin", "password": "remotepass"}).encode(),
                {"Content-Type": "application/json", "X-Forwarded-For": "203.0.113.195"},
            )
            r_login = conn.getresponse()
            self.assertEqual(r_login.status, 200)
            cookie_hdr = r_login.getheader("Set-Cookie")
            cookie_val = [c.strip() for c in cookie_hdr.split(";") if c.strip().startswith("admin_session=")][0]
            r_login.read()

            # Remote request with valid session cookie and proxy header succeeds!
            conn.request(
                "GET",
                "/admin/api/dashboard",
                headers={"Cookie": cookie_val, "CF-Connecting-IP": "198.51.100.22"},
            )
            resp_auth = conn.getresponse()
            self.assertEqual(resp_auth.status, 200)
            resp_auth.read()
        finally:
            conn.close()
            http_srv.shutdown()
            http_srv.server_close()

    def test_admin_logout_flow(self):
        """POST /admin/api/logout deletes session from DB, clears cookie, and invalidates subsequent requests."""
        from http.client import HTTPConnection
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        self.store.add_admin("jin", "logoutpass")

        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)

            # Log in
            conn.request("POST", "/admin/api/login", json.dumps({"name": "jin", "password": "logoutpass"}).encode(), {"Content-Type": "application/json"})
            r_login = conn.getresponse()
            self.assertEqual(r_login.status, 200)
            cookie_hdr = r_login.getheader("Set-Cookie")
            cookie_val = [c.strip() for c in cookie_hdr.split(";") if c.strip().startswith("admin_session=")][0]
            r_login.read()

            self.assertEqual(len(self.store.q("SELECT * FROM admin_sessions").fetchall()), 1)

            # Access succeeds
            conn.request("GET", "/admin/api/dashboard", headers={"Cookie": cookie_val})
            r_dash = conn.getresponse()
            self.assertEqual(r_dash.status, 200)
            r_dash.read()

            # Logout
            conn.request("POST", "/admin/api/logout", b"{}", {"Content-Type": "application/json", "X-Admin": "1", "Cookie": cookie_val})
            r_logout = conn.getresponse()
            self.assertEqual(r_logout.status, 200)
            cookie_out = r_logout.getheader("Set-Cookie")
            self.assertIn("Max-Age=0", cookie_out)
            self.assertIn("admin_session=", cookie_out)
            r_logout.read()

            # Session row deleted
            self.assertEqual(len(self.store.q("SELECT * FROM admin_sessions").fetchall()), 0)

            # Subsequent access returns 401
            conn.request("GET", "/admin/api/dashboard", headers={"Cookie": cookie_val})
            r_after = conn.getresponse()
            self.assertEqual(r_after.status, 401)
            r_after.read()
        finally:
            conn.close()
            http_srv.shutdown()
            http_srv.server_close()

    def test_cli_add_and_remove_admin(self):
        """CLI flags --add-admin (asks with getpass twice) and --remove-admin work correctly."""
        self.store = Store(self.db_path)
        self.assertEqual(self.store.admin_count(), 0)
        self.store.db.close()
        self.store = None

        # 1. --add-admin with mismatched passwords prints error and exits 1
        with patch("sys.argv", ["server.py", "--db", self.db_path, "--add-admin", "cliadmin"]):
            with patch("getpass.getpass", side_effect=["passA", "passB"]):
                with self.assertRaises(SystemExit) as cm:
                    server.main()
                self.assertEqual(cm.exception.code, 1)

        # 2. --add-admin with matching passwords succeeds
        with patch("sys.argv", ["server.py", "--db", self.db_path, "--add-admin", "cliadmin"]):
            with patch("getpass.getpass", side_effect=["correctpass", "correctpass"]):
                server.main()

        store2 = Store(self.db_path)
        self.assertEqual(store2.admin_count(), 1)
        row = store2.q("SELECT * FROM admins WHERE name='cliadmin'").fetchone()
        self.assertIsNotNone(row)
        self.assertTrue(verify_admin_password("correctpass", row["pw_hash"], row["salt"]))
        store2.db.close()

        # 3. --remove-admin removes admin and their sessions
        with patch("sys.argv", ["server.py", "--db", self.db_path, "--remove-admin", "cliadmin"]):
            server.main()

        store3 = Store(self.db_path)
        self.assertEqual(store3.admin_count(), 0)

    def test_html_scripts_node_check(self):
        """Extract each *_HTML page's <script> and verify syntax with node --check when node is on PATH."""
        if not shutil.which("node"):
            raise unittest.SkipTest("node not on PATH")
        pages = {
            "LOGIN_HTML": LOGIN_HTML,
            "ADMIN_HTML": ADMIN_HTML,
            "HISTORY_HTML": HISTORY_HTML,
        }
        for name, html_content in pages.items():
            scripts = re.findall(r"<script>(.*?)</script>", html_content, re.DOTALL)
            self.assertTrue(len(scripts) > 0, f"No scripts found in {name}")
            for i, script in enumerate(scripts):
                proc = subprocess.run(
                    ["node", "--check"],
                    input=script,
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                )
                self.assertEqual(
                    proc.returncode,
                    0,
                    f"Syntax error in {name} script #{i + 1}:\n{proc.stderr}",
                )


class TestFightHistory(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.NamedTemporaryFile(delete=False, suffix=".db")
        self.tmp.close()
        self.db_path = self.tmp.name
        self.store = Store(self.db_path)

    def tearDown(self):
        import shutil
        if self.store is not None:
            self.store.db.close()
            self.store = None
        for path in (self.db_path, f"{self.db_path}-wal", f"{self.db_path}-shm"):
            if os.path.exists(path):
                try:
                    os.remove(path)
                except OSError:
                    pass
        logs_dir = os.path.join(os.path.dirname(self.db_path), "vs_logs")
        if os.path.isdir(logs_dir):
            shutil.rmtree(logs_dir, ignore_errors=True)

    def _create_account(self, device_seed, name="Player"):
        dev_id = hashlib.sha256(device_seed.encode("utf-8")).hexdigest()
        res = self.store.auth_device({"device": dev_id, "build": 100}, ip="127.0.0.1")
        acc = self.store.auth_token(res["token"])
        if name != "Player":
            self.store.q("UPDATE accounts SET name=? WHERE id=?", (name, acc["id"]))
            acc = self.store.auth_token(res["token"])
        return res["token"], acc

    def test_history_token_creation_and_expiry(self):
        """Page token is valid 10 min, sha256 stored in db, expires after 10 min."""
        tok_a, acc_a = self._create_account("dev_a", "Alice")
        t0 = 1700000000.0

        with patch("server.now", return_value=t0):
            res = self.store.history_token_v2({}, auth=f"Bearer {tok_a}")
            self.assertTrue(res["ok"])
            page_tok = res["token"]
            self.assertEqual(res["expires"], t0 + 600.0)

            # Store only sha256 in db
            expected_hash = hashlib.sha256(page_tok.encode("utf-8")).hexdigest()
            row = self.store.q("SELECT * FROM page_tokens WHERE token_hash=?", (expected_hash,)).fetchone()
            self.assertIsNotNone(row)
            self.assertEqual(row["account_id"], acc_a["id"])

            # Valid page token works on /v2/history
            hist = self.store.history_v2({}, auth=f"Bearer {page_tok}")
            self.assertTrue(hist["ok"])
            self.assertEqual(hist["player"]["id"], acc_a["id"])

        # Advance clock by 601s (past 10 min)
        with patch("server.now", return_value=t0 + 601.0):
            with self.assertRaises(ApiError) as cm:
                self.store.history_v2({}, auth=f"Bearer {page_tok}")
            self.assertEqual(cm.exception.status, 401)

    def test_history_page_token_scope(self):
        """Page token accepted for /v2/history* only, never for anything else."""
        tok_a, acc_a = self._create_account("dev_scope_a", "Alice")
        t0 = 1700000000.0

        with patch("server.now", return_value=t0):
            res = self.store.history_token_v2({}, auth=f"Bearer {tok_a}")
            page_tok = res["token"]

            # Accepted for all /v2/history* routes
            h1 = self.store.history_v2({}, auth=f"Bearer {page_tok}")
            self.assertTrue(h1["ok"])

            h2 = self.store.history_away_v2({}, auth=f"Bearer {page_tok}")
            self.assertTrue(h2["ok"])

            h3 = self.store.history_rating_v2({"days": 30}, auth=f"Bearer {page_tok}")
            self.assertTrue(h3["ok"])

            # REJECTED for non-history routes
            with self.assertRaises(ApiError) as cm1:
                self.store.me_v2(f"Bearer {page_tok}")
            self.assertEqual(cm1.exception.status, 401)

            with self.assertRaises(ApiError) as cm2:
                self.store.fight_start_v2({"defender": "some_def"}, auth=f"Bearer {page_tok}")
            self.assertEqual(cm2.exception.status, 401)

            # A page token can't mint another page token
            with self.assertRaises(ApiError) as cm3:
                self.store.history_token_v2({}, auth=f"Bearer {page_tok}")
            self.assertEqual(cm3.exception.status, 401)

    def test_history_privacy(self):
        """Only attacker or defender can view fight detail (otherwise 404). History list only for caller."""
        tok_a, acc_a = self._create_account("dev_priv_a", "Alice")
        tok_b, acc_b = self._create_account("dev_priv_b", "Bob")
        tok_c, acc_c = self._create_account("dev_priv_c", "Charlie")
        t0 = 1700000000.0

        # Create a fight between Alice and Bob
        cur = self.store.q(
            """
            INSERT INTO fights (mode, attacker, defender, attacker_name, defender_name, started, ended, winner, rounds_a, rounds_d, rated, status)
            VALUES ('dojo', ?, ?, 'Alice', 'Bob', ?, ?, ?, 2, 1, 1, 'ok')
            """,
            (acc_a["id"], acc_b["id"], t0 - 100, t0 - 50, acc_a["id"]),
        )
        fid = cur.lastrowid
        self.store.q(
            "INSERT INTO rating_events (player, fight_id, before, after, expected, k, reason_codes, rule_version, created) "
            "VALUES (?, ?, 1000.0, 1016.0, 0.5, 32.0, '[\"win\"]', 1, ?)",
            (acc_a["id"], fid, t0 - 50),
        )
        self.store.q(
            "INSERT INTO rating_events (player, fight_id, before, after, expected, k, reason_codes, rule_version, created) "
            "VALUES (?, ?, 1000.0, 984.0, 0.5, 32.0, '[\"loss\"]', 1, ?)",
            (acc_b["id"], fid, t0 - 50),
        )

        with patch("server.now", return_value=t0):
            # Alice can view (200)
            det_a = self.store.history_fight_v2({"fight_id": fid}, auth=f"Bearer {tok_a}")
            self.assertTrue(det_a["ok"])
            self.assertEqual(det_a["fight"]["opponent_name"], "Bob")
            self.assertTrue(det_a["fight"]["win"])
            self.assertEqual(det_a["rating"]["change"], 16.0)

            # Bob can view (200)
            det_b = self.store.history_fight_v2({"fight_id": fid}, auth=f"Bearer {tok_b}")
            self.assertTrue(det_b["ok"])
            self.assertEqual(det_b["fight"]["opponent_name"], "Alice")
            self.assertFalse(det_b["fight"]["win"])
            self.assertEqual(det_b["rating"]["change"], -16.0)

            # Charlie (not in fight) receives 404!
            with self.assertRaises(ApiError) as cm:
                self.store.history_fight_v2({"fight_id": fid}, auth=f"Bearer {tok_c}")
            self.assertEqual(cm.exception.status, 404)

            # Non-existent fight returns 404
            with self.assertRaises(ApiError) as cm2:
                self.store.history_fight_v2({"fight_id": 99999}, auth=f"Bearer {tok_a}")
            self.assertEqual(cm2.exception.status, 404)

            # Charlie's list has 0 fights
            hist_c = self.store.history_v2({}, auth=f"Bearer {tok_c}")
            self.assertEqual(len(hist_c["fights"]), 0)

            # Passing player_id in body is ignored (only caller's rows)
            hist_spoof = self.store.history_v2({"player_id": acc_a["id"]}, auth=f"Bearer {tok_c}")
            self.assertEqual(len(hist_spoof["fights"]), 0)

    def test_history_list_modes_tags_and_pagination(self):
        """List filters by mode, shows Basic/Unrated/Voided tags, supports cursor pagination."""
        tok_a, acc_a = self._create_account("dev_list_a", "Alice")
        tok_b, acc_b = self._create_account("dev_list_b", "Bob")
        t0 = 1700000000.0

        # Fight 1: Dojo Attack, rated, with rounds
        c1 = self.store.q(
            "INSERT INTO fights (mode, attacker, defender, attacker_name, defender_name, started, ended, winner, rounds_a, rounds_d, rated, status) "
            "VALUES ('dojo', ?, ?, 'Alice', 'Bob', ?, ?, ?, 2, 0, 1, 'ok')",
            (acc_a["id"], acc_b["id"], t0 - 300, t0 - 250, acc_a["id"]),
        )
        f1_id = c1.lastrowid
        self.store.q("INSERT INTO fight_rounds (fight_id, round_no, winner, damage, created) VALUES (?, 1, ?, 100, ?)", (f1_id, acc_a["id"], t0 - 260))
        self.store.q("INSERT INTO rating_events (player, fight_id, before, after, expected, k, reason_codes, rule_version, created) VALUES (?, ?, 1000, 1014, 0.5, 32, '[\"win\"]', 1, ?)", (acc_a["id"], f1_id, t0 - 250))

        # Fight 2: Dojo Defence, unrated, no rounds (Basic + Unrated)
        c2 = self.store.q(
            "INSERT INTO fights (mode, attacker, defender, attacker_name, defender_name, started, ended, winner, rounds_a, rounds_d, rated, status) "
            "VALUES ('dojo', ?, ?, 'Bob', 'Alice', ?, ?, ?, 1, 2, 0, 'ok')",
            (acc_b["id"], acc_a["id"], t0 - 200, t0 - 150, acc_a["id"]),
        )
        f2_id = c2.lastrowid

        # Fight 3: VS fight, voided
        c3 = self.store.q(
            "INSERT INTO fights (mode, attacker, defender, attacker_name, defender_name, started, ended, winner, rounds_a, rounds_d, rated, status) "
            "VALUES ('vs', ?, ?, 'Alice', 'Bob', ?, ?, ?, 2, 1, 1, 'voided')",
            (acc_a["id"], acc_b["id"], t0 - 100, t0 - 50, acc_a["id"]),
        )
        f3_id = c3.lastrowid

        with patch("server.now", return_value=t0):
            # All fights
            h_all = self.store.history_v2({"mode": "all"}, auth=f"Bearer {tok_a}")
            self.assertEqual(len(h_all["fights"]), 3)

            # Check tags on Fight 2 (Basic + Unrated)
            f2_view = next(f for f in h_all["fights"] if f["fight_id"] == f2_id)
            self.assertTrue(f2_view["is_basic"])
            self.assertTrue(f2_view["is_unrated"])

            # Check tags on Fight 3 (Voided)
            f3_view = next(f for f in h_all["fights"] if f["fight_id"] == f3_id)
            self.assertTrue(f3_view["is_voided"])

            # Filter: dojo_attack
            h_atk = self.store.history_v2({"mode": "dojo_attack"}, auth=f"Bearer {tok_a}")
            self.assertEqual(len(h_atk["fights"]), 1)
            self.assertEqual(h_atk["fights"][0]["fight_id"], f1_id)

            # Filter: dojo_defence
            h_def = self.store.history_v2({"mode": "dojo_defence"}, auth=f"Bearer {tok_a}")
            self.assertEqual(len(h_def["fights"]), 1)
            self.assertEqual(h_def["fights"][0]["fight_id"], f2_id)

            # Filter: vs
            h_vs = self.store.history_v2({"mode": "vs"}, auth=f"Bearer {tok_a}")
            self.assertEqual(len(h_vs["fights"]), 1)
            self.assertEqual(h_vs["fights"][0]["fight_id"], f3_id)

            # Pagination limit=1
            p1 = self.store.history_v2({"limit": 1}, auth=f"Bearer {tok_a}")
            self.assertEqual(len(p1["fights"]), 1)
            self.assertEqual(p1["fights"][0]["fight_id"], f3_id)
            self.assertIsNotNone(p1["next_cursor"])

            # Page 2 using before
            p2 = self.store.history_v2({"limit": 1, "before": p1["next_cursor"]}, auth=f"Bearer {tok_a}")
            self.assertEqual(len(p2["fights"]), 1)
            self.assertEqual(p2["fights"][0]["fight_id"], f2_id)

    def test_history_away_summary(self):
        """Away summary tracks defences since last call, stores last_away_check, resets on next call."""
        tok_a, acc_a = self._create_account("dev_away_a", "Alice")
        tok_b, acc_b = self._create_account("dev_away_b", "Bob")
        t0 = 1700000000.0

        # Bob attacks Alice twice
        # Defence 1: Alice loses 14.5
        c1 = self.store.q(
            "INSERT INTO fights (mode, attacker, defender, attacker_name, defender_name, started, ended, winner, rounds_a, rounds_d, rated, status) "
            "VALUES ('dojo', ?, ?, 'Bob', 'Alice', ?, ?, ?, 2, 0, 1, 'ok')",
            (acc_b["id"], acc_a["id"], t0 - 200, t0 - 150, acc_b["id"]),
        )
        f1_id = c1.lastrowid
        self.store.q("INSERT INTO rating_events (player, fight_id, before, after, created) VALUES (?, ?, 1000.0, 985.5, ?)", (acc_a["id"], f1_id, t0 - 150))

        # Defence 2: Alice wins 12.0
        c2 = self.store.q(
            "INSERT INTO fights (mode, attacker, defender, attacker_name, defender_name, started, ended, winner, rounds_a, rounds_d, rated, status) "
            "VALUES ('dojo', ?, ?, 'Bob', 'Alice', ?, ?, ?, 1, 2, 1, 'ok')",
            (acc_b["id"], acc_a["id"], t0 - 100, t0 - 50, acc_a["id"]),
        )
        f2_id = c2.lastrowid
        self.store.q("INSERT INTO rating_events (player, fight_id, before, after, created) VALUES (?, ?, 985.5, 997.5, ?)", (acc_a["id"], f2_id, t0 - 50))

        with patch("server.now", return_value=t0):
            # First call: reports 2 defences, 1 win, 1 loss, net -2.5
            away1 = self.store.history_away_v2({}, auth=f"Bearer {tok_a}")
            self.assertTrue(away1["ok"])
            self.assertEqual(away1["total"], 2)
            self.assertEqual(away1["wins"], 1)
            self.assertEqual(away1["losses"], 1)
            self.assertEqual(away1["net_rating_change"], -2.5)

            # Verify last_away_check is saved
            acc_check = self.store.q("SELECT last_away_check FROM accounts WHERE id=?", (acc_a["id"],)).fetchone()
            self.assertEqual(acc_check["last_away_check"], t0)

            # Second call: 0 new defences since t0
            away2 = self.store.history_away_v2({}, auth=f"Bearer {tok_a}")
            self.assertEqual(away2["total"], 0)
            self.assertEqual(away2["wins"], 0)
            self.assertEqual(away2["losses"], 0)
            self.assertEqual(away2["net_rating_change"], 0.0)

    def test_history_report_rate_limit_and_permissions(self):
        """Report creates flags row, enforces max 5 per player per UTC day, only for caller's fights."""
        tok_a, acc_a = self._create_account("dev_rep_a", "Alice")
        tok_b, acc_b = self._create_account("dev_rep_b", "Bob")
        tok_c, acc_c = self._create_account("dev_rep_c", "Charlie")
        t0 = 1700000000.0  # UTC timestamp

        fights = []
        for i in range(6):
            cur = self.store.q(
                "INSERT INTO fights (mode, attacker, defender, started, ended, winner, rounds_a, rounds_d, rated, status) "
                "VALUES ('dojo', ?, ?, ?, ?, ?, 2, 0, 1, 'ok')",
                (acc_a["id"], acc_b["id"], t0 - 600 + i * 50, t0 - 550 + i * 50, acc_a["id"]),
            )
            fights.append(cur.lastrowid)

        with patch("server.now", return_value=t0):
            # Charlie (not in fight 0) tries to report -> 403
            with self.assertRaises(ApiError) as cm:
                self.store.history_report_v2({"fight_id": fights[0], "reason": "suspect"}, auth=f"Bearer {tok_c}")
            self.assertEqual(cm.exception.status, 403)

            # Alice reports first 5 fights -> all succeed (200)
            for i in range(5):
                rep = self.store.history_report_v2({"fight_id": fights[i], "reason": f"report {i}"}, auth=f"Bearer {tok_a}")
                self.assertTrue(rep["ok"])

            # 6th report in same UTC day -> 429
            with self.assertRaises(ApiError) as cm2:
                self.store.history_report_v2({"fight_id": fights[5], "reason": "one too many"}, auth=f"Bearer {tok_a}")
            self.assertEqual(cm2.exception.status, 429)

            # Flags row was written with kind 'player_report'
            flags = self.store.q("SELECT * FROM flags WHERE kind='player_report'").fetchall()
            self.assertEqual(len(flags), 5)
            self.assertEqual(flags[0]["account_id"], acc_b["id"])
            detail = json.loads(flags[0]["detail"])
            self.assertEqual(detail["reported_by"], acc_a["id"])

        # Advance to next UTC day (+86400s) -> reporting allowed again
        with patch("server.now", return_value=t0 + 86400.0):
            rep_next = self.store.history_report_v2({"fight_id": fights[5], "reason": "new day"}, auth=f"Bearer {tok_a}")
            self.assertTrue(rep_next["ok"])

    def test_history_rating_trend_points(self):
        """Endpoint /v2/history/rating returns caller's rating points from rating_events over requested days."""
        t0 = 1700000000.0
        with patch("server.now", return_value=t0 - 25 * 86400):
            tok_a, acc_a = self._create_account("dev_trend_a", "Alice")

        # Event 1: 20 days ago
        self.store.q(
            "INSERT INTO rating_events (player, fight_id, before, after, created) VALUES (?, 1, 1000.0, 1015.0, ?)",
            (acc_a["id"], t0 - 20 * 86400),
        )
        # Event 2: 5 days ago
        self.store.q(
            "INSERT INTO rating_events (player, fight_id, before, after, created) VALUES (?, 2, 1015.0, 1030.0, ?)",
            (acc_a["id"], t0 - 5 * 86400),
        )

        with patch("server.now", return_value=t0):
            # 7 days filter: only event 2
            r7 = self.store.history_rating_v2({"days": 7}, auth=f"Bearer {tok_a}")
            self.assertEqual(len(r7["points"]), 1)
            self.assertEqual(r7["points"][0]["fight_id"], 2)
            self.assertEqual(r7["points"][0]["delta"], 15.0)

            # 30 days filter: 3 events (initial registration + event 1 + event 2)
            r30 = self.store.history_rating_v2({"days": 30}, auth=f"Bearer {tok_a}")
            self.assertEqual(len(r30["points"]), 3)

    def test_history_retention_cleanup(self):
        """Retention cleanup clears round detail and team snapshots older than 180 days, keeps fights & rating_events."""
        tok_a, acc_a = self._create_account("dev_ret_a", "Alice")
        tok_b, acc_b = self._create_account("dev_ret_b", "Bob")
        t0 = 1700000000.0

        # Fight 1: 200 days old (older than 180 days)
        t_old = t0 - 200 * 86400
        c1 = self.store.q(
            "INSERT INTO fights (mode, attacker, defender, started, ended, winner, rounds_a, rounds_d, rated, status, defender_team, attacker_team) "
            "VALUES ('dojo', ?, ?, ?, ?, ?, 2, 0, 1, 'ok', '{\"def\":\"old\"}', '{\"atk\":\"old\"}')",
            (acc_a["id"], acc_b["id"], t_old - 60, t_old, acc_a["id"]),
        )
        f1_id = c1.lastrowid
        self.store.q("INSERT INTO fight_rounds (fight_id, round_no, winner, damage, created) VALUES (?, 1, ?, 100, ?)", (f1_id, acc_a["id"], t_old))
        self.store.q("INSERT INTO rating_events (player, fight_id, before, after, created) VALUES (?, ?, 1000.0, 1020.0, ?)", (acc_a["id"], f1_id, t_old))

        # Fight 2: 10 days old (newer than 180 days)
        t_new = t0 - 10 * 86400
        c2 = self.store.q(
            "INSERT INTO fights (mode, attacker, defender, started, ended, winner, rounds_a, rounds_d, rated, status, defender_team, attacker_team) "
            "VALUES ('dojo', ?, ?, ?, ?, ?, 2, 1, 1, 'ok', '{\"def\":\"new\"}', '{\"atk\":\"new\"}')",
            (acc_a["id"], acc_b["id"], t_new - 60, t_new, acc_a["id"]),
        )
        f2_id = c2.lastrowid
        self.store.q("INSERT INTO fight_rounds (fight_id, round_no, winner, damage, created) VALUES (?, 1, ?, 80, ?)", (f2_id, acc_a["id"], t_new))
        self.store.q("INSERT INTO rating_events (player, fight_id, before, after, created) VALUES (?, ?, 1020.0, 1035.0, ?)", (acc_a["id"], f2_id, t_new))

        with patch("server.now", return_value=t0):
            # Run retention cleanup
            self.store.cleanup_retention(180)

            # Fight 1 checks:
            # - fights row still exists
            f1 = self.store.q("SELECT * FROM fights WHERE id=?", (f1_id,)).fetchone()
            self.assertIsNotNone(f1)
            # - team snapshots cleared
            self.assertIsNone(f1["defender_team"])
            self.assertIsNone(f1["attacker_team"])
            # - round detail cleared
            rc1 = self.store.q("SELECT COUNT(*) FROM fight_rounds WHERE fight_id=?", (f1_id,)).fetchone()[0]
            self.assertEqual(rc1, 0)
            # - rating_events preserved
            re1 = self.store.q("SELECT * FROM rating_events WHERE fight_id=?", (f1_id,)).fetchone()
            self.assertIsNotNone(re1)

            # Fight 2 checks (newer):
            f2 = self.store.q("SELECT * FROM fights WHERE id=?", (f2_id,)).fetchone()
            self.assertIsNotNone(f2["defender_team"])
            self.assertIsNotNone(f2["attacker_team"])
            rc2 = self.store.q("SELECT COUNT(*) FROM fight_rounds WHERE fight_id=?", (f2_id,)).fetchone()[0]
            self.assertEqual(rc2, 1)

            # Invariant check: sum over rating_events equals player's current rating
            self.store.q("UPDATE accounts SET rating=1035.0 WHERE id=?", (acc_a["id"],))
            sum_delta = self.store.q("SELECT SUM(after - before) FROM rating_events WHERE player=?", (acc_a["id"],)).fetchone()[0]
            self.assertEqual(sum_delta, 1035.0)

    def test_history_html_page_http(self):
        """HTTP GET /history?t=<token> returns 200 HTML, rejected without/with invalid token."""
        from http.server import ThreadingHTTPServer
        from http.client import HTTPConnection

        tok_a, acc_a = self._create_account("dev_html_a", "Alice")
        t0 = 1700000000.0

        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            with patch("server.now", return_value=t0):
                # 1. No token -> 401
                conn1 = HTTPConnection("127.0.0.1", port)
                conn1.request("GET", "/history")
                r1 = conn1.getresponse()
                self.assertEqual(r1.status, 401)
                r1.read()
                conn1.close()

                # 2. Invalid token -> 401
                conn2 = HTTPConnection("127.0.0.1", port)
                conn2.request("GET", "/history?t=invalid_token_123")
                r2 = conn2.getresponse()
                self.assertEqual(r2.status, 401)
                r2.read()
                conn2.close()

                # 3. Create valid page token
                res_tok = self.store.history_token_v2({}, auth=f"Bearer {tok_a}")
                ptok = res_tok["token"]

                # 4. Valid token -> 200 text/html
                conn3 = HTTPConnection("127.0.0.1", port)
                conn3.request("GET", f"/history?t={ptok}")
                r3 = conn3.getresponse()
                self.assertEqual(r3.status, 200)
                self.assertIn("text/html", r3.headers.get("Content-Type", ""))
                html = r3.read().decode("utf-8")
                self.assertIn("Fight History", html)
                self.assertIn("detailModal", html)
                self.assertIn("awayBanner", html)
                self.assertIn("btnOpenReport", html)
                self.assertIn("function esc(", html)
                self.assertNotIn("<script src=", html)  # self-contained, no external JS
                self.assertNotIn("<link rel=\"stylesheet\"", html)  # no external CSS
                conn3.close()

            # 5. After token expiry -> 401
            with patch("server.now", return_value=t0 + 601.0):
                conn4 = HTTPConnection("127.0.0.1", port)
                conn4.request("GET", f"/history?t={ptok}")
                r4 = conn4.getresponse()
                self.assertEqual(r4.status, 401)
                r4.read()
                conn4.close()
        finally:
            http_srv.shutdown()
            http_srv.server_close()

    def test_admin_fight_detail_endpoint(self):
        """Admin can fetch fight detail via GET /admin/api/fight?id=<fid>."""
        tok_a, acc_a = self._create_account("dev_adm_a", "Alice")
        tok_b, acc_b = self._create_account("dev_adm_b", "Bob")
        t0 = 1700000000.0

        cur = self.store.q(
            "INSERT INTO fights (mode, attacker, defender, attacker_name, defender_name, started, ended, winner, rounds_a, rounds_d, rated, status) "
            "VALUES ('dojo', ?, ?, 'Alice', 'Bob', ?, ?, ?, 2, 1, 1, 'ok')",
            (acc_a["id"], acc_b["id"], t0 - 60, t0, acc_a["id"]),
        )
        fid = cur.lastrowid
        self.store.q("INSERT INTO fight_rounds (fight_id, round_no, winner, damage, created) VALUES (?, 1, ?, 90, ?)", (fid, acc_a["id"], t0))
        self.store.q("INSERT INTO rating_events (player, fight_id, before, after, created) VALUES (?, ?, 1000, 1016, ?)", (acc_a["id"], fid, t0))

        detail = self.store.admin_fight_detail(fid)
        self.assertTrue(detail["ok"])
        self.assertEqual(detail["fight"]["id"], fid)
        self.assertEqual(len(detail["rounds"]), 1)
        self.assertEqual(len(detail["rating_events"]), 1)






class TestRankedSeasons(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.NamedTemporaryFile(delete=False, suffix=".db")
        self.tmp.close()
        self.db_path = self.tmp.name
        self.store = Store(self.db_path)
        self.backups_tmp = tempfile.TemporaryDirectory()
        self.store.backups_dir = self.backups_tmp.name

    def tearDown(self):
        if self.store is not None:
            self.store.db.close()
            self.store = None
        self.backups_tmp.cleanup()
        for path in (self.db_path, f"{self.db_path}-wal", f"{self.db_path}-shm"):
            if os.path.exists(path):
                try:
                    os.remove(path)
                except OSError:
                    pass

    def _create_account(self, device_seed, name="Player", age_days=10, t=1700000000.0):
        dev_id = hashlib.sha256(device_seed.encode("utf-8")).hexdigest()
        created_t = t - age_days * 86400
        self.ip_counter = getattr(self, "ip_counter", 0) + 1
        fake_ip = f"10.0.{self.ip_counter // 256}.{self.ip_counter % 256}"
        with patch("server.now", return_value=t):
            res = self.store.auth_device({"device": dev_id, "build": 100}, ip=fake_ip)
            acc = self.store.auth_token(res["token"])
        self.store.q("UPDATE accounts SET created=? WHERE id=?", (created_t, acc["id"]))
        if name != "Player":
            self.store.q("UPDATE accounts SET name=? WHERE id=?", (name, acc["id"]))
            self.store.q("UPDATE players SET name=? WHERE id=?", (name, acc["id"]))
            with patch("server.now", return_value=t):
                acc = self.store.auth_token(res["token"])
        return res["token"], acc

    def _setup_dojo(self, token, player_id):
        dojo_obj = {
            "fighters": [
                {
                    "productid": "jin",
                    "characterInfo": {
                        "cachedInfo": {"maxHp": 100},
                        "health": {"hp": 100},
                        "progression": {"level": 10},
                    },
                }
            ]
        }
        self.store.put_dojo({"playerId": player_id, "token": token, "dojo": dojo_obj})

    def _run_fight(self, tok_a, acc_a, tok_d, acc_d, win=True, t=1700000000.0):
        with patch("server.now", return_value=t):
            self._setup_dojo(tok_d, acc_d["id"])
            self._setup_dojo(tok_a, acc_a["id"])
            st = self.store.fight_start_v2({"defender": acc_d["id"]}, auth=f"Bearer {tok_a}")
        fid = st["fight_id"]
        total_hp = 100
        damage = total_hp if win else 50
        duration = 25.0
        with patch("server.now", return_value=t + duration):
            res = self.store.fight_end_v2(
                {"fight_id": fid, "win": win, "damage": damage, "rounds": 1},
                auth=f"Bearer {tok_a}",
            )
        return fid, res

    def test_season_tables_and_columns_exist(self):
        """Verify all season tables and columns are created properly."""
        tables = [r[0] for r in self.store.q("SELECT name FROM sqlite_master WHERE type='table'").fetchall()]
        self.assertIn("seasons", tables)
        self.assertIn("season_ratings", tables)
        self.assertIn("season_results", tables)
        self.assertIn("badges", tables)
        self.assertIn("season_holds", tables)
        self.assertIn("season_reports", tables)

        f_cols = [r[1] for r in self.store.q("PRAGMA table_info(fights)").fetchall()]
        self.assertIn("season_id", f_cols)
        self.assertIn("season_delta_a", f_cols)
        self.assertIn("season_delta_d", f_cols)

    def test_lazy_season_rating_initialization(self):
        """Season ratings are created lazily on first access with placement attacks = 5."""
        tok_a, acc_a = self._create_account("dev_a", "Alice")
        t0 = 1700000000.0
        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)
            self.assertEqual(cur["id"], 1)

            sr = self.store.get_or_create_season_rating(1, acc_a["id"])
            self.assertEqual(sr["rating"], 1000.0)
            self.assertEqual(sr["placement_left"], 5)
            self.assertEqual(sr["attacks"], 0)
            self.assertEqual(sr["wins"], 0)
            self.assertEqual(sr["distinct_opps"], 0)

    def test_soft_reset_formula(self):
        """R_new = 1000 + 0.5 * (R_old - 1000). 1400->1200, 800->900, 1000->1000."""
        tok_a, acc_a = self._create_account("dev_a", "Alice")
        tok_b, acc_b = self._create_account("dev_b", "Bob")
        tok_c, acc_c = self._create_account("dev_c", "Charlie")

        # Create Season 1 ratings
        self.store.q("INSERT INTO seasons (id, name, starts_at, ends_at, state) VALUES (1, 'S1', 100, 200, 'closed')")
        self.store.q("INSERT INTO seasons (id, name, starts_at, ends_at, state) VALUES (2, 'S2', 200, 300, 'active')")

        self.store.q("INSERT INTO season_ratings (season_id, player_no, account_id, rating) VALUES (1, ?, ?, 1400.0)", (acc_a["player_no"], acc_a["id"]))
        self.store.q("INSERT INTO season_ratings (season_id, player_no, account_id, rating) VALUES (1, ?, ?, 800.0)", (acc_b["player_no"], acc_b["id"]))
        self.store.q("INSERT INTO season_ratings (season_id, player_no, account_id, rating) VALUES (1, ?, ?, 1000.0)", (acc_c["player_no"], acc_c["id"]))

        sr_a = self.store.get_or_create_season_rating(2, acc_a["id"])
        sr_b = self.store.get_or_create_season_rating(2, acc_b["id"])
        sr_c = self.store.get_or_create_season_rating(2, acc_c["id"])

        self.assertEqual(sr_a["rating"], 1200.0)
        self.assertEqual(sr_b["rating"], 900.0)
        self.assertEqual(sr_c["rating"], 1000.0)

    def test_fight_start_stamps_season_id(self):
        """/v2/fight/start sets fights.season_id to active season id."""
        t0 = 1700000000.0
        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)
            tok_a, acc_a = self._create_account("dev_a", "Alice")
            tok_b, acc_b = self._create_account("dev_b", "Bob")
            self._setup_dojo(tok_b, acc_b["id"])

            st = self.store.fight_start_v2({"defender": acc_b["id"]}, auth=f"Bearer {tok_a}")
            fid = st["fight_id"]
            row = self.store.q("SELECT season_id FROM fights WHERE id=?", (fid,)).fetchone()
            self.assertEqual(row["season_id"], cur["id"])

    def test_placement_k_for_first_5_attacks(self):
        """First 5 attacks use placement K=48, subsequent attacks use K=32."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice")
        tok_b, acc_b = self._create_account("dev_b", "Bob")

        with patch("server.now", return_value=t0):
            self.store.ensure_current_season(t0)

        # Alice attacks Bob 5 times (placement)
        for i in range(5):
            fid, res = self._run_fight(tok_a, acc_a, tok_b, acc_b, win=True, t=t0 + i * 3600)
            sr_a = self.store.get_or_create_season_rating(1, acc_a["id"])
            self.assertEqual(sr_a["placement_left"], 4 - i)

        # On the 6th attack, placement_left is 0
        sr_a = self.store.get_or_create_season_rating(1, acc_a["id"])
        self.assertEqual(sr_a["placement_left"], 0)

        fid6, res6 = self._run_fight(tok_a, acc_a, tok_b, acc_b, win=True, t=t0 + 6 * 3600)
        sr_a6 = self.store.get_or_create_season_rating(1, acc_a["id"])
        self.assertEqual(sr_a6["placement_left"], 0)

    def test_defender_loss_halved_and_capped_at_60_per_day(self):
        """Defender loses 0.5 x attacker gain, capped at 60 points per UTC day."""
        t0 = 1700000000.0  # arbitrary timestamp
        tok_a, acc_a = self._create_account("dev_a", "Alice")
        tok_d, acc_d = self._create_account("dev_d", "Defender")

        with patch("server.now", return_value=t0):
            self.store.ensure_current_season(t0)
            # Give defender higher initial rating so attacker gain is significant
            self.store.q("UPDATE season_ratings SET rating=1500.0 WHERE season_id=1 AND account_id=?", (acc_d["id"],))

            fid, res = self._run_fight(tok_a, acc_a, tok_d, acc_d, win=True, t=t0)
            fight_row = self.store.q("SELECT season_delta_a, season_delta_d FROM fights WHERE id=?", (fid,)).fetchone()
            gain_a = fight_row["season_delta_a"]
            loss_d = -fight_row["season_delta_d"]
            self.assertAlmostEqual(loss_d, 0.5 * gain_a, places=5)

            # Accumulate 60 points of defender loss artificially
            self.store.q(
                "INSERT INTO fights (attacker, defender, season_id, ended, winner, season_delta_a, season_delta_d, closed, status) "
                "VALUES ('other', ?, 1, ?, 'other', 120.0, -60.0, 1, 'ok')",
                (acc_d["id"], t0),
            )
            tok_c, acc_c = self._create_account("dev_c", "Charlie")
            fid2, res2 = self._run_fight(tok_c, acc_c, tok_d, acc_d, win=True, t=t0 + 100)
            f2 = self.store.q("SELECT season_delta_a, season_delta_d FROM fights WHERE id=?", (fid2,)).fetchone()
            self.assertGreater(f2["season_delta_a"], 0.0)
            self.assertEqual(f2["season_delta_d"], 0.0)  # Capped at 60 points loss

    def test_same_defender_gain_limit_3_per_day(self):
        """Attacker full gain max 3 per day from same defender, 4th gain is 0."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice")
        tok_b, acc_b = self._create_account("dev_b", "Bob")

        with patch("server.now", return_value=t0):
            self.store.ensure_current_season(t0)

        # 3 wins on same UTC day
        deltas = []
        for i in range(3):
            fid, res = self._run_fight(tok_a, acc_a, tok_b, acc_b, win=True, t=t0 + i * 100)
            f = self.store.q("SELECT season_delta_a, season_delta_d FROM fights WHERE id=?", (fid,)).fetchone()
            self.assertGreater(f["season_delta_a"], 0.0)
            deltas.append(f["season_delta_a"])

        # 4th win on same UTC day yields 0 gain and 0 defender loss
        fid4, res4 = self._run_fight(tok_a, acc_a, tok_b, acc_b, win=True, t=t0 + 400)
        f4 = self.store.q("SELECT season_delta_a, season_delta_d FROM fights WHERE id=?", (fid4,)).fetchone()
        self.assertEqual(f4["season_delta_a"], 0.0)
        self.assertEqual(f4["season_delta_d"], 0.0)

        # Attacking on next UTC day resets the limit
        next_day_t = t0 + 86400 + 100
        fid5, res5 = self._run_fight(tok_a, acc_a, tok_b, acc_b, win=True, t=next_day_t)
        f5 = self.store.q("SELECT season_delta_a, season_delta_d FROM fights WHERE id=?", (fid5,)).fetchone()
        self.assertGreater(f5["season_delta_a"], 0.0)

    def test_qualifying_requirements(self):
        """Qualifying needs 10 ranked attacks vs 5 distinct opponents."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice")

        with patch("server.now", return_value=t0):
            self.store.ensure_current_season(t0)

            # Not qualified initially
            cur = self.store.season_current_v2(auth=f"Bearer {tok_a}")
            self.assertFalse(cur["qualified"])
            self.assertEqual(cur["tier"], "Unranked")

            # Alice attacks 4 different opponents 10 times total
            defenders = [self._create_account(f"dev_d_{i}", f"Def_{i}") for i in range(4)]
            for i in range(10):
                d_tok, d_acc = defenders[i % 4]
                self._run_fight(tok_a, acc_a, d_tok, d_acc, win=True, t=t0 + i * 100)

            sr = self.store.get_or_create_season_rating(1, acc_a["id"])
            self.assertEqual(sr["attacks"], 10)
            self.assertEqual(sr["distinct_opps"], 4)
            cur = self.store.season_current_v2(auth=f"Bearer {tok_a}")
            self.assertFalse(cur["qualified"])
            self.assertEqual(cur["tier"], "Unranked")

            # Alice attacks a 5th opponent
            d5_tok, d5_acc = self._create_account("dev_d_5", "Def_5")
            self._run_fight(tok_a, acc_a, d5_tok, d5_acc, win=True, t=t0 + 2000)

            sr = self.store.get_or_create_season_rating(1, acc_a["id"])
            self.assertEqual(sr["attacks"], 11)
            self.assertEqual(sr["distinct_opps"], 5)
            cur = self.store.season_current_v2(auth=f"Bearer {tok_a}")
            self.assertTrue(cur["qualified"])
            self.assertNotEqual(cur["tier"], "Unranked")

    def test_rewards_only_for_accounts_at_least_7_days_old(self):
        """Accounts < 7 days old at rollover do not receive badges."""
        t0 = 1700000000.0
        # Account created 3 days ago
        tok_young, acc_young = self._create_account("dev_young", "Young", age_days=3, t=t0)
        # Account created 10 days ago
        tok_old, acc_old = self._create_account("dev_old", "Old", age_days=10, t=t0)

        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)
            # Make both qualify
            defenders = [self._create_account(f"dev_tgt_{i}", f"Tgt_{i}", age_days=10, t=t0) for i in range(5)]
            for i in range(10):
                d_tok, d_acc = defenders[i % 5]
                self._run_fight(tok_young, acc_young, d_tok, d_acc, win=True, t=t0 + i * 50)
                self._run_fight(tok_old, acc_old, d_tok, d_acc, win=True, t=t0 + i * 50 + 25)

            # Trigger rollover
            rollover_t = cur["ends_at"] + 1000
            # Ensure young account is 3 days old at rollover, and old account is 10 days old
            self.store.q("UPDATE accounts SET created=? WHERE id=?", (rollover_t - 3 * 86400, acc_young["id"]))
            self.store.q("UPDATE accounts SET created=? WHERE id=?", (rollover_t - 10 * 86400, acc_old["id"]))
            self.store.check_season_rollover(t=rollover_t, force=True)

            # Old account has badge
            b_old = self.store.q("SELECT * FROM badges WHERE account_id=?", (acc_old["id"],)).fetchone()
            self.assertIsNotNone(b_old)

            # Young account has NO badge
            b_young = self.store.q("SELECT * FROM badges WHERE account_id=?", (acc_young["id"],)).fetchone()
            self.assertIsNone(b_young)

    def test_rollover_grace_window(self):
        """Late reported fights count during grace window; rollover waits until grace window ends."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice")
        tok_b, acc_b = self._create_account("dev_b", "Bob")

        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)
            ends_at = cur["ends_at"]

            # Start fight 60s before ends_at
            fight_start_t = ends_at - 60
            self._setup_dojo(tok_b, acc_b["id"])
            with patch("server.now", return_value=fight_start_t):
                st = self.store.fight_start_v2({"defender": acc_b["id"]}, auth=f"Bearer {tok_a}")
            fid = st["fight_id"]

            # Attempt rollover at ends_at + 300s (inside 15 min grace window)
            res_early = self.store.check_season_rollover(t=ends_at + 300)
            self.assertFalse(res_early)
            s_check = self.store.q("SELECT state FROM seasons WHERE id=1").fetchone()
            self.assertEqual(s_check["state"], "active")

            # Report fight result at ends_at + 300s
            with patch("server.now", return_value=ends_at + 300):
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 100, "rounds": 1}, auth=f"Bearer {tok_a}")

            # Rollover after ends_at + 15 min grace (ends_at + 901s)
            res_rollover = self.store.check_season_rollover(t=ends_at + 901)
            self.assertTrue(res_rollover)

            s1 = self.store.q("SELECT state FROM seasons WHERE id=1").fetchone()
            self.assertEqual(s1["state"], "closed")
            s2 = self.store.q("SELECT state FROM seasons WHERE id=2").fetchone()
            self.assertEqual(s2["state"], "active")

    def test_rollover_twice_grants_nothing_new(self):
        """Rollover job is idempotent; repeated executions grant nothing new."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice", age_days=10, t=t0)
        defenders = [self._create_account(f"dev_opp_{i}", f"Opp_{i}", age_days=10, t=t0) for i in range(5)]

        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)
            for i in range(10):
                d_tok, d_acc = defenders[i % 5]
                self._run_fight(tok_a, acc_a, d_tok, d_acc, win=True, t=t0 + i * 50)

            # First rollover
            res1 = self.store.check_season_rollover(t=cur["ends_at"] + 1000, force=True)
            self.assertTrue(res1)
            badges_count1 = self.store.q("SELECT COUNT(*) FROM badges").fetchone()[0]
            results_count1 = self.store.q("SELECT COUNT(*) FROM season_results").fetchone()[0]
            self.assertGreater(badges_count1, 0)

            # Second rollover at the same time
            res2 = self.store.check_season_rollover(t=cur["ends_at"] + 1000, force=False)
            self.assertFalse(res2)
            badges_count2 = self.store.q("SELECT COUNT(*) FROM badges").fetchone()[0]
            results_count2 = self.store.q("SELECT COUNT(*) FROM season_results").fetchone()[0]
            self.assertEqual(badges_count1, badges_count2)
            self.assertEqual(results_count1, results_count2)

    def test_fewer_than_3_qualifiers_no_champion(self):
        """If fewer than 3 players qualify in the season, no one gets Champion tier."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice", age_days=10, t=t0)
        tok_b, acc_b = self._create_account("dev_b", "Bob", age_days=10, t=t0)
        defenders = [self._create_account(f"def_q_{i}", f"Def_{i}", age_days=10, t=t0) for i in range(5)]

        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)
            # Give both high rating >= 1450
            self.store.q("UPDATE accounts SET rating=1500.0 WHERE id IN (?, ?)", (acc_a["id"], acc_b["id"]))

            # Alice and Bob both qualify (10 attacks vs 5 opps)
            for i in range(10):
                d_tok, d_acc = defenders[i % 5]
                self._run_fight(tok_a, acc_a, d_tok, d_acc, win=True, t=t0 + i * 30)
                self._run_fight(tok_b, acc_b, d_tok, d_acc, win=True, t=t0 + i * 30 + 15)

            # Ensure their season ratings are >= 1450
            self.store.q("UPDATE season_ratings SET rating=1500.0 WHERE account_id=?", (acc_a["id"],))
            self.store.q("UPDATE season_ratings SET rating=1480.0 WHERE account_id=?", (acc_b["id"],))

            # Rollover with only 2 qualifiers
            self.store.check_season_rollover(t=cur["ends_at"] + 1000, force=True)

            res_a = self.store.q("SELECT * FROM season_results WHERE account_id=?", (acc_a["id"],)).fetchone()
            res_b = self.store.q("SELECT * FROM season_results WHERE account_id=?", (acc_b["id"],)).fetchone()

            # Fewer than 3 qualifiers = Diamond instead of Champion
            self.assertEqual(res_a["tier"], "Diamond")
            self.assertEqual(res_b["tier"], "Diamond")
            self.assertNotEqual(res_a["tier"], "Champion")

    def test_three_qualifiers_grants_champion_to_top_three(self):
        """When 3 or more qualify, top 3 with rating >= 1450 get Champion tier."""
        t0 = 1700000000.0
        players = [self._create_account(f"dev_p_{i}", f"Player_{i}", age_days=10, t=t0) for i in range(3)]
        defenders = [self._create_account(f"def_p_{i}", f"Def_{i}", age_days=10, t=t0) for i in range(5)]

        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)
            for p_tok, p_acc in players:
                for i in range(10):
                    d_tok, d_acc = defenders[i % 5]
                    self._run_fight(p_tok, p_acc, d_tok, d_acc, win=True, t=t0 + i * 20)
                self.store.q("UPDATE season_ratings SET rating=1460.0 WHERE account_id=?", (p_acc["id"],))

            self.store.check_season_rollover(t=cur["ends_at"] + 1000, force=True)

            for p_tok, p_acc in players:
                res = self.store.q("SELECT * FROM season_results WHERE account_id=?", (p_acc["id"],)).fetchone()
                self.assertEqual(res["tier"], "Champion")

    def test_season_backup_created_and_not_pruned(self):
        """Rollover creates backups/season-<n>.db and prune_backups preserves it."""
        t0 = 1700000000.0
        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)
            self.store.check_season_rollover(t=cur["ends_at"] + 1000, force=True)

            backup_file = os.path.join(self.store.backups_dir, "season-1.db")
            self.assertTrue(os.path.exists(backup_file))

            # Run prune with keep=0
            pruned = self.store.prune_backups(keep=0)
            self.assertTrue(os.path.exists(backup_file))
            self.assertNotIn("season-1.db", pruned)

    def test_rollover_crash_recovery(self):
        """Rollover resumes cleanly if season was left in state 'closing'."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice", age_days=10, t=t0)
        defenders = [self._create_account(f"def_c_{i}", f"Def_{i}", age_days=10, t=t0) for i in range(5)]

        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)
            for i in range(10):
                d_tok, d_acc = defenders[i % 5]
                self._run_fight(tok_a, acc_a, d_tok, d_acc, win=True, t=t0 + i * 20)

            # Simulate crash after marking closing
            self.store.q("UPDATE seasons SET state='closing' WHERE id=1")

            # Next rollover call resumes
            res = self.store.check_season_rollover(t=cur["ends_at"] + 1000)
            self.assertTrue(res)
            s1 = self.store.q("SELECT state FROM seasons WHERE id=1").fetchone()
            self.assertEqual(s1["state"], "closed")
            b = self.store.q("SELECT * FROM badges WHERE account_id=?", (acc_a["id"],)).fetchone()
            self.assertIsNotNone(b)

    def test_endpoints_v2_season(self):
        """Test /v2/season/current, /v2/season/board, /v2/season/history, /v2/badge/show."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice", age_days=10, t=t0)
        defenders = [self._create_account(f"def_e_{i}", f"Def_{i}", age_days=10, t=t0) for i in range(5)]

        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)

            # /v2/season/current
            c_info = self.store.season_current_v2(auth=f"Bearer {tok_a}")
            self.assertTrue(c_info["ok"])
            self.assertEqual(c_info["season_id"], 1)
            self.assertEqual(c_info["rating"], 1000.0)

            # Qualify Alice
            for i in range(10):
                d_tok, d_acc = defenders[i % 5]
                self._run_fight(tok_a, acc_a, d_tok, d_acc, win=True, t=t0 + i * 20)

            # /v2/season/board
            board_res = self.store.season_board_v2({}, auth=f"Bearer {tok_a}")
            self.assertEqual(board_res["season_id"], 1)
            self.assertEqual(len(board_res["board"]), 1)
            self.assertEqual(board_res["board"][0]["PlayFabId"], acc_a["id"])

            # Close season and grant badge
            self.store.check_season_rollover(t=cur["ends_at"] + 1000, force=True)

            # /v2/season/history
            hist = self.store.season_history_v2(auth=f"Bearer {tok_a}")
            self.assertTrue(hist["ok"])
            self.assertEqual(len(hist["history"]), 1)
            self.assertEqual(hist["history"][0]["season_id"], 1)
            earned_badge = hist["history"][0]["badge"]
            self.assertIsNotNone(earned_badge)

            # /v2/badge/show - set shown badge
            show_res = self.store.badge_show_v2({"badge_id": earned_badge}, auth=f"Bearer {tok_a}")
            self.assertTrue(show_res["ok"])
            self.assertEqual(show_res["shown"], earned_badge)

            # /v2/badge/show with unowned badge -> 404
            with self.assertRaises(ApiError) as ctx:
                self.store.badge_show_v2({"badge_id": "Unowned Badge"}, auth=f"Bearer {tok_a}")
            self.assertEqual(ctx.exception.status, 404)

    def test_leaderboards_season_and_badge_integration(self):
        """Leaderboard answers from current season's qualified players with badge in display name."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice", age_days=10, t=t0)
        tok_b, acc_b = self._create_account("dev_b", "Bob", age_days=10, t=t0)
        defenders = [self._create_account(f"def_l_{i}", f"Def_{i}", age_days=10, t=t0) for i in range(5)]

        with patch("server.now", return_value=t0):
            # 1. Fallback when no season exists
            lb_no_season = self.store.leaderboard_v2({})
            self.assertIn("Leaderboard", lb_no_season)

            # 2. Season 1: Alice qualifies, closes season, earns S1 badge
            cur = self.store.ensure_current_season(t0)
            for i in range(10):
                d_tok, d_acc = defenders[i % 5]
                self._run_fight(tok_a, acc_a, d_tok, d_acc, win=True, t=t0 + i * 20)
            self.store.check_season_rollover(t=cur["ends_at"] + 1000, force=True)

            # In Season 2: Alice qualifies again
            cur2 = self.store.get_active_season()
            self.assertEqual(cur2["id"], 2)
            for i in range(10):
                d_tok, d_acc = defenders[i % 5]
                self._run_fight(tok_a, acc_a, d_tok, d_acc, win=True, t=t0 + 2000 + i * 20)

            # Leaderboard shows Alice with S1 badge in DisplayName ('Alice · S1 ...')
            lb_v2 = self.store.leaderboard_v2({})
            self.assertEqual(len(lb_v2["Leaderboard"]), 1)
            item = lb_v2["Leaderboard"][0]
            self.assertEqual(item["PlayFabId"], acc_a["id"])
            self.assertIn(" · S1 ", item["DisplayName"])

            # v1 keeps the overall board: old APKs never move season ratings
            lb_v1 = self.store.leaderboard({"playerId": acc_a["id"], "token": self.store.q("SELECT token FROM players WHERE id=?", (acc_a["id"],)).fetchone()["token"]})
            self.assertGreater(len(lb_v1["Leaderboard"]), 1)

    def test_admin_cli_and_hold_regrant(self):
        """Test admin season hold, regrant, close now, and status."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice", age_days=10, t=t0)
        defenders = [self._create_account(f"def_h_{i}", f"Def_{i}", age_days=10, t=t0) for i in range(5)]

        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)
            for i in range(10):
                d_tok, d_acc = defenders[i % 5]
                self._run_fight(tok_a, acc_a, d_tok, d_acc, win=True, t=t0 + i * 20)

            # Status check
            status = self.store.get_season_status()
            self.assertTrue(status["active"])
            self.assertEqual(status["qualified_count"], 1)

            # Hold player Alice
            hold_res = self.store.admin_season_hold(acc_a["player_no"])
            self.assertTrue(hold_res["ok"])
            self.assertTrue(hold_res["held"])

            # Close season now
            close_res = self.store.admin_season_close_now()
            self.assertEqual(close_res["closed_season_id"], 1)

            # Alice was held -> NO badge granted
            b = self.store.q("SELECT * FROM badges WHERE account_id=?", (acc_a["id"],)).fetchone()
            self.assertIsNone(b)

            # Admin regrant season 1 rewards -> badge is granted
            regrant_res = self.store.admin_season_regrant(1)
            self.assertEqual(regrant_res["granted_count"], 1)
            b2 = self.store.q("SELECT * FROM badges WHERE account_id=?", (acc_a["id"],)).fetchone()
            self.assertIsNotNone(b2)

            # Admin overview API
            overview = self.store.admin_seasons_overview()
            self.assertTrue(overview["ok"])
            self.assertEqual(len(overview["past_seasons"]), 1)

    def test_public_hall_of_fame_html(self):
        """GET /halloffame renders public self-contained HTML without player IDs."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice <Winner>", age_days=10, t=t0)
        defenders = [self._create_account(f"def_hof_{i}", f"Def_{i}", age_days=10, t=t0) for i in range(5)]

        with patch("server.now", return_value=t0):
            # Before any closed seasons
            html_empty = self.store.render_hall_of_fame_html()
            self.assertIn("Hall of Fame", html_empty)
            self.assertIn("No completed seasons yet", html_empty)

            # Run and close season 1
            cur = self.store.ensure_current_season(t0)
            for i in range(10):
                d_tok, d_acc = defenders[i % 5]
                self._run_fight(tok_a, acc_a, d_tok, d_acc, win=True, t=t0 + i * 20)
            self.store.check_season_rollover(t=cur["ends_at"] + 1000, force=True)

            html_closed = self.store.render_hall_of_fame_html()
            self.assertIn("Hall of Fame", html_closed)
            # Escaped player name
            self.assertIn("Alice &lt;Winner&gt;", html_closed)
            self.assertNotIn("Alice <Winner>", html_closed)
            # NO player IDs
            self.assertNotIn(acc_a["id"], html_closed)
            self.assertNotIn(f"#{acc_a['player_no']:06d}", html_closed)
            # Self-contained
            self.assertNotIn("<script src=", html_closed)
            self.assertNotIn('<link rel="stylesheet"', html_closed)

    def test_overall_rating_sum_invariant_still_holds(self):
        """accounts.rating and rating_events SUM invariant holds alongside season_ratings."""
        t0 = 1700000000.0
        tok_a, acc_a = self._create_account("dev_a", "Alice", age_days=10, t=t0)
        tok_b, acc_b = self._create_account("dev_b", "Bob", age_days=10, t=t0)

        with patch("server.now", return_value=t0):
            self.store.ensure_current_season(t0)
            self._run_fight(tok_a, acc_a, tok_b, acc_b, win=True, t=t0)
            self._run_fight(tok_b, acc_b, tok_a, acc_a, win=True, t=t0 + 100)

            # Check accounts.rating equals SUM(after - before) over rating_events for both players
            for acc in (acc_a, acc_b):
                cur_acc = self.store.q("SELECT rating FROM accounts WHERE id=?", (acc["id"],)).fetchone()
                event_sum = self.store.q(
                    "SELECT SUM(after - before) FROM rating_events WHERE player=?",
                    (acc["id"],),
                ).fetchone()[0]
                self.assertAlmostEqual(cur_acc["rating"], event_sum, places=5)

    def test_configurable_season_length(self):
        """Season duration can be set for tests (e.g. 1 hour)."""
        t0 = 1700000000.0
        self.store.set_season_duration(3600)
        with patch("server.now", return_value=t0):
            cur = self.store.ensure_current_season(t0)
            self.assertEqual(cur["ends_at"], t0 + 3600)


class TestVsSystem(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.NamedTemporaryFile(delete=False, suffix=".db")
        self.tmp.close()
        self.db_path = self.tmp.name
        self.store = Store(self.db_path)
        self.ip_counter = 0

    def tearDown(self):
        import shutil
        if self.store is not None:
            self.store.db.close()
            self.store = None
        for path in (self.db_path, f"{self.db_path}-wal", f"{self.db_path}-shm"):
            if os.path.exists(path):
                try:
                    os.remove(path)
                except OSError:
                    pass
        logs_dir = os.path.join(os.path.dirname(self.db_path), "vs_logs")
        if os.path.isdir(logs_dir):
            shutil.rmtree(logs_dir, ignore_errors=True)

    def _create_player(self, seed, name=None, t=1700000000.0):
        dev_id = hashlib.sha256(seed.encode("utf-8")).hexdigest()
        self.ip_counter += 1
        fake_ip = f"10.2.{self.ip_counter // 256}.{self.ip_counter % 256}"
        with patch("server.now", return_value=t):
            res = self.store.auth_device({"device": dev_id, "build": 100}, ip=fake_ip)
            acc = self.store.auth_token(res["token"])
        if name:
            self.store.q("UPDATE accounts SET name=? WHERE id=?", (name, acc["id"]))
            self.store.q("UPDATE players SET name=? WHERE id=?", (name, acc["id"]))
            with patch("server.now", return_value=t):
                acc = self.store.auth_token(res["token"])
        return res["token"], acc

    def test_reports_agree_rated_and_rating_events(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("host_1", "HostP", t=t0)
        tok_g, acc_g = self._create_player("guest_1", "GuestP", t=t0)
        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room1", t0)

        with patch("server.now", return_value=t0 + 10):
            res_h = self.store.vs_result({
                "match_id": mid,
                "won": True,
                "my_hp": 8000,
                "opp_hp": 0,
                "rounds_won": 2,
                "rounds_lost": 1,
            }, auth=f"Bearer {tok_h}")
            self.assertEqual(res_h["status"], "live")

            res_g = self.store.vs_result({
                "match_id": mid,
                "won": False,
                "my_hp": 0,
                "opp_hp": 8000,
                "rounds_won": 1,
                "rounds_lost": 2,
            }, auth=f"Bearer {tok_g}")
            self.assertEqual(res_g["status"], "rated")

        m = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
        self.assertEqual(m["status"], "rated")
        self.assertEqual(m["winner_no"], acc_h["player_no"])
        self.assertIsNotNone(m["host_rating_before"])
        self.assertIsNotNone(m["host_rating_after"])
        self.assertGreater(m["host_rating_after"], m["host_rating_before"])
        self.assertLess(m["guest_rating_after"], m["guest_rating_before"])

        # Check accounts
        h_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_h["id"],)).fetchone()
        g_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_g["id"],)).fetchone()
        self.assertEqual(h_acc["vs_wins"], 1)
        self.assertEqual(h_acc["vs_losses"], 0)
        self.assertEqual(g_acc["vs_wins"], 0)
        self.assertEqual(g_acc["vs_losses"], 1)

        # Check vs_rating_events
        revs = self.store.q("SELECT * FROM vs_rating_events WHERE match_id=?", (mid,)).fetchall()
        self.assertEqual(len(revs), 2)

    def test_reports_disagree_disputed_flag_409(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("host_dis", "HostDis", t=t0)
        tok_g, acc_g = self._create_player("guest_dis", "GuestDis", t=t0)
        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_dis", t0)

        with patch("server.now", return_value=t0 + 10):
            res_h = self.store.vs_result({
                "match_id": mid,
                "won": True,
                "my_hp": 5000,
                "opp_hp": 0,
                "rounds_won": 2,
                "rounds_lost": 0,
            }, auth=f"Bearer {tok_h}")
            self.assertEqual(res_h["status"], "live")

            with self.assertRaises(ApiError) as ctx:
                self.store.vs_result({
                    "match_id": mid,
                    "won": True,  # Disagreement: both claim win
                    "my_hp": 5000,
                    "opp_hp": 0,
                    "rounds_won": 2,
                    "rounds_lost": 0,
                }, auth=f"Bearer {tok_g}")
            self.assertEqual(ctx.exception.status, 409)

        m = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
        self.assertEqual(m["status"], "disputed")
        self.assertIsNone(m["winner_no"])

        # Row written to flags
        flags = self.store.q("SELECT * FROM flags WHERE kind='vs_dispute'").fetchall()
        self.assertGreaterEqual(len(flags), 1)
        detail = json.loads(flags[0]["detail"])
        self.assertEqual(detail["match_id"], mid)

        # No rating events
        revs = self.store.q("SELECT * FROM vs_rating_events WHERE match_id=?", (mid,)).fetchall()
        self.assertEqual(len(revs), 0)

    def test_same_player_self_play_unrated(self):
        t0 = 1700000000.0
        tok, acc = self._create_player("self_p", "SelfP", t=t0)
        mid = self.store.create_vs_match(acc["player_no"], acc["player_no"], "room_self", t0)

        with patch("server.now", return_value=t0 + 10):
            self.store.vs_result({
                "match_id": mid,
                "won": True,
                "my_hp": 5000,
                "opp_hp": 0,
                "rounds_won": 2,
                "rounds_lost": 0,
            }, auth=f"Bearer {tok}")
            res = self.store.vs_result({
                "match_id": mid,
                "won": False,
                "my_hp": 0,
                "opp_hp": 5000,
                "rounds_won": 0,
                "rounds_lost": 2,
            }, auth=f"Bearer {tok}")
            self.assertEqual(res["status"], "unrated")

        m = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
        self.assertEqual(m["status"], "unrated")
        self.assertEqual(m["winner_no"], acc["player_no"])
        self.assertEqual(self.store.q("SELECT COUNT(*) FROM vs_rating_events WHERE match_id=?", (mid,)).fetchone()[0], 0)
        self.assertEqual(self.store.q("SELECT vs_rating FROM accounts WHERE id=?", (acc["id"],)).fetchone()["vs_rating"], 1000.0)

    def test_unauthenticated_reports_unrated(self):
        t0 = 1700000000.0
        tok_g, acc_g = self._create_player("guest_unauth", "GuestU", t=t0)
        mid = self.store.create_vs_match(None, acc_g["player_no"], "room_unauth", t0)
        host_rep = json.dumps({"won": False, "my_hp": 0, "opp_hp": 5000, "rounds_won": 0, "rounds_lost": 2})
        self.store.q("UPDATE vs_matches SET host_report=? WHERE id=?", (host_rep, mid))

        with patch("server.now", return_value=t0 + 10):
            res_g = self.store.vs_result({
                "match_id": mid,
                "won": True,
                "my_hp": 5000,
                "opp_hp": 0,
                "rounds_won": 2,
                "rounds_lost": 0,
            }, auth=f"Bearer {tok_g}")
            self.assertEqual(res_g["status"], "unrated")

        m = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
        self.assertEqual(m["status"], "unrated")
        self.assertEqual(m["winner_no"], acc_g["player_no"])
        self.assertEqual(self.store.q("SELECT COUNT(*) FROM vs_rating_events WHERE match_id=?", (mid,)).fetchone()[0], 0)
        self.assertEqual(self.store.q("SELECT vs_rating FROM accounts WHERE id=?", (acc_g["id"],)).fetchone()["vs_rating"], 1000.0)

    def test_idempotent_report_repeat_returns_cached(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("host_idem", "HostIdem", t=t0)
        tok_g, acc_g = self._create_player("guest_idem", "GuestIdem", t=t0)
        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_idem", t0)

        body = {
            "match_id": mid,
            "won": True,
            "my_hp": 5000,
            "opp_hp": 0,
            "rounds_won": 2,
            "rounds_lost": 0,
            "idem": "req-12345",
        }
        with patch("server.now", return_value=t0 + 10):
            res1 = self.store.vs_result(body, auth=f"Bearer {tok_h}")
            res2 = self.store.vs_result(body, auth=f"Bearer {tok_h}")
            self.assertEqual(res1, res2)

    def test_second_report_different_idem_409_conflict(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("host_dup", "HostDup", t=t0)
        tok_g, acc_g = self._create_player("guest_dup", "GuestDup", t=t0)
        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_dup", t0)

        with patch("server.now", return_value=t0 + 10):
            self.store.vs_result({
                "match_id": mid,
                "won": True,
                "my_hp": 5000,
                "opp_hp": 0,
                "rounds_won": 2,
                "rounds_lost": 0,
                "idem": "idem-first",
            }, auth=f"Bearer {tok_h}")

            with self.assertRaises(ApiError) as ctx:
                self.store.vs_result({
                    "match_id": mid,
                    "won": True,
                    "my_hp": 5000,
                    "opp_hp": 0,
                    "rounds_won": 2,
                    "rounds_lost": 0,
                    "idem": "idem-second",
                }, auth=f"Bearer {tok_h}")
            self.assertEqual(ctx.exception.status, 409)

    def test_report_submitted_after_25m_410_gone(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("host_exp", "HostExp", t=t0)
        tok_g, acc_g = self._create_player("guest_exp", "GuestExp", t=t0)
        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_exp", t0)

        with patch("server.now", return_value=t0 + 25 * 60 + 1):
            with self.assertRaises(ApiError) as ctx:
                self.store.vs_result({
                    "match_id": mid,
                    "won": True,
                    "my_hp": 5000,
                    "opp_hp": 0,
                    "rounds_won": 2,
                    "rounds_lost": 0,
                }, auth=f"Bearer {tok_h}")
            self.assertEqual(ctx.exception.status, 410)

    def test_validation_bounds(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("host_val", "HostVal", t=t0)
        tok_g, acc_g = self._create_player("guest_val", "GuestVal", t=t0)
        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_val", t0)

        bad_cases = [
            {"won": "yes"},  # not boolean
            {"my_hp": -1},
            {"my_hp": 100001},
            {"opp_hp": -5},
            {"rounds_won": 6},
            {"rounds_won": True},  # bool rejected
            {"rounds_lost": -1},
        ]
        for bc in bad_cases:
            payload = {
                "match_id": mid,
                "won": True,
                "my_hp": 5000,
                "opp_hp": 0,
                "rounds_won": 2,
                "rounds_lost": 0,
            }
            payload.update(bc)
            with patch("server.now", return_value=t0 + 10):
                with self.assertRaises(ApiError) as ctx:
                    self.store.vs_result(payload, auth=f"Bearer {tok_h}")
                self.assertEqual(ctx.exception.status, 400)

    def test_sweep_single_report_peer_dropped_rated_reporter_wins(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("host_sw1", "HostSW1", t=t0)
        tok_g, acc_g = self._create_player("guest_sw1", "GuestSW1", t=t0)
        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_sw1", t0)

        class FakeConn:
            def __init__(self, p_no, side, alive=False):
                self.player_no = p_no
                self.side = side
                self.alive = alive

        c_host = FakeConn(acc_h["player_no"], "host", False)
        c_guest = FakeConn(acc_g["player_no"], "guest", True)

        with patch("server.now", return_value=t0 + 30):
            self.store.record_vs_match_drop_or_end(mid, c_host, c_guest)

        with patch("server.now", return_value=t0 + 40):
            self.store.vs_result({
                "match_id": mid,
                "won": True,
                "my_hp": 5000,
                "opp_hp": 0,
                "rounds_won": 2,
                "rounds_lost": 0,
            }, auth=f"Bearer {tok_g}")

        closed = self.store.sweep_vs_matches(now_ts=t0 + 30 + 125)
        self.assertEqual(closed, 1)

        m = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
        self.assertEqual(m["status"], "rated")
        self.assertEqual(m["winner_no"], acc_g["player_no"])

        g_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_g["id"],)).fetchone()
        h_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_h["id"],)).fetchone()
        self.assertGreater(g_acc["vs_rating"], 1000.0)
        self.assertLess(h_acc["vs_rating"], 1000.0)
        self.assertEqual(h_acc["vs_quits"], 1)
        self.assertEqual(g_acc["vs_quits"], 0)

    def test_sweep_no_reports_or_non_reporter_did_not_drop_no_contest(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("host_sw2", "HostSW2", t=t0)
        tok_g, acc_g = self._create_player("guest_sw2", "GuestSW2", t=t0)

        mid_a = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_a", t0)
        self.store.q("UPDATE vs_matches SET ended_at=? WHERE id=?", (t0 + 10, mid_a))
        closed_a = self.store.sweep_vs_matches(now_ts=t0 + 10 + 121)
        self.assertEqual(closed_a, 1)
        m_a = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid_a,)).fetchone()
        self.assertEqual(m_a["status"], "no_contest")
        self.assertIsNone(m_a["winner_no"])

        mid_b = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_b", t0)
        closed_b = self.store.sweep_vs_matches(now_ts=t0 + 1201)
        self.assertEqual(closed_b, 1)
        m_b = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid_b,)).fetchone()
        self.assertEqual(m_b["status"], "no_contest")

        mid_c = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_c", t0)
        self.store.q("UPDATE vs_matches SET ended_at=? WHERE id=?", (t0 + 10, mid_c))
        with patch("server.now", return_value=t0 + 20):
            self.store.vs_result({
                "match_id": mid_c,
                "won": True,
                "my_hp": 5000,
                "opp_hp": 0,
                "rounds_won": 2,
                "rounds_lost": 0,
            }, auth=f"Bearer {tok_h}")
        closed_c = self.store.sweep_vs_matches(now_ts=t0 + 10 + 125)
        self.assertEqual(closed_c, 1)
        m_c = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid_c,)).fetchone()
        self.assertEqual(m_c["status"], "no_contest")

    def test_anti_farm_cap_5_per_day(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("host_farm", "HostFarm", t=t0)
        tok_g, acc_g = self._create_player("guest_farm", "GuestFarm", t=t0)

        for i in range(5):
            mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], f"room_{i}", t0 + i * 60)
            with patch("server.now", return_value=t0 + i * 60 + 10):
                self.store.vs_result({
                    "match_id": mid, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0,
                }, auth=f"Bearer {tok_h}")
                res = self.store.vs_result({
                    "match_id": mid, "won": False, "my_hp": 0, "opp_hp": 5000, "rounds_won": 0, "rounds_lost": 2,
                }, auth=f"Bearer {tok_g}")
                self.assertEqual(res["status"], "rated")

        mid_6 = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_6", t0 + 600)
        with patch("server.now", return_value=t0 + 610):
            self.store.vs_result({
                "match_id": mid_6, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0,
            }, auth=f"Bearer {tok_h}")
            res_6 = self.store.vs_result({
                "match_id": mid_6, "won": False, "my_hp": 0, "opp_hp": 5000, "rounds_won": 0, "rounds_lost": 2,
            }, auth=f"Bearer {tok_g}")
            self.assertEqual(res_6["status"], "unrated")

        m6 = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid_6,)).fetchone()
        self.assertEqual(m6["status"], "unrated")
        self.assertEqual(m6["winner_no"], acc_h["player_no"])

        t_next_day = t0 + 86400 + 600
        mid_7 = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_7", t_next_day)
        with patch("server.now", return_value=t_next_day + 10):
            self.store.vs_result({
                "match_id": mid_7, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0,
            }, auth=f"Bearer {tok_h}")
            res_7 = self.store.vs_result({
                "match_id": mid_7, "won": False, "my_hp": 0, "opp_hp": 5000, "rounds_won": 0, "rounds_lost": 2,
            }, auth=f"Bearer {tok_g}")
            self.assertEqual(res_7["status"], "rated")

    def test_rating_invariant_sum_after_before(self):
        t0 = 1700000000.0
        tok_a, acc_a = self._create_player("inv_a", "PlayerA", t=t0)
        tok_b, acc_b = self._create_player("inv_b", "PlayerB", t=t0)
        tok_c, acc_c = self._create_player("inv_c", "PlayerC", t=t0)

        pairs = [(tok_a, acc_a, tok_b, acc_b), (tok_b, acc_b, tok_c, acc_c), (tok_c, acc_c, tok_a, acc_a)]
        for i, (tok_1, p1, tok_2, p2) in enumerate(pairs):
            mid = self.store.create_vs_match(p1["player_no"], p2["player_no"], f"room_inv_{i}", t0 + i * 60)
            with patch("server.now", return_value=t0 + i * 60 + 10):
                self.store.vs_result({
                    "match_id": mid, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0,
                }, auth=f"Bearer {tok_1}")
                self.store.vs_result({
                    "match_id": mid, "won": False, "my_hp": 0, "opp_hp": 5000, "rounds_won": 0, "rounds_lost": 2,
                }, auth=f"Bearer {tok_2}")

        for p in (acc_a, acc_b, acc_c):
            cur_acc = self.store.q("SELECT vs_rating FROM accounts WHERE id=?", (p["id"],)).fetchone()
            sum_deltas = self.store.q(
                "SELECT COALESCE(SUM(after - before), 0.0) FROM vs_rating_events WHERE player_no=?",
                (p["player_no"],),
            ).fetchone()[0]
            self.assertAlmostEqual(cur_acc["vs_rating"] - 1000.0, sum_deltas, places=5)

    def test_leaderboard_threshold_and_sorting(self):
        t0 = 1700000000.0
        tok_a, acc_a = self._create_player("lb_a", "AliceLB", t=t0)
        tok_b, acc_b = self._create_player("lb_b", "BobLB", t=t0)
        tok_c, acc_c = self._create_player("lb_c", "CharlieLB", t=t0)

        for i in range(2):
            mid = self.store.create_vs_match(acc_a["player_no"], acc_b["player_no"], f"lb_ab_{i}", t0 + i * 60)
            with patch("server.now", return_value=t0 + i * 60 + 10):
                self.store.vs_result({"match_id": mid, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0}, auth=f"Bearer {tok_a}")
                self.store.vs_result({"match_id": mid, "won": False, "my_hp": 0, "opp_hp": 5000, "rounds_won": 0, "rounds_lost": 2}, auth=f"Bearer {tok_b}")

        mid_bc = self.store.create_vs_match(acc_b["player_no"], acc_c["player_no"], "lb_bc_0", t0 + 200)
        with patch("server.now", return_value=t0 + 210):
            self.store.vs_result({"match_id": mid_bc, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0}, auth=f"Bearer {tok_b}")
            self.store.vs_result({"match_id": mid_bc, "won": False, "my_hp": 0, "opp_hp": 5000, "rounds_won": 0, "rounds_lost": 2}, auth=f"Bearer {tok_c}")

        lb = self.store.vs_leaderboard()
        top = lb["top"]
        self.assertEqual(len(top), 1)
        self.assertEqual(top[0]["player_no"], acc_b["player_no"])
        self.assertEqual(top[0]["rank"], 1)
        self.assertEqual(top[0]["vs_wins"], 1)
        self.assertEqual(top[0]["vs_losses"], 2)

        mid_ac = self.store.create_vs_match(acc_a["player_no"], acc_c["player_no"], "lb_ac_0", t0 + 300)
        with patch("server.now", return_value=t0 + 310):
            self.store.vs_result({"match_id": mid_ac, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0}, auth=f"Bearer {tok_a}")
            self.store.vs_result({"match_id": mid_ac, "won": False, "my_hp": 0, "opp_hp": 5000, "rounds_won": 0, "rounds_lost": 2}, auth=f"Bearer {tok_c}")

        lb2 = self.store.vs_leaderboard()
        top2 = lb2["top"]
        self.assertEqual(len(top2), 2)
        self.assertEqual(top2[0]["player_no"], acc_a["player_no"])
        self.assertEqual(top2[0]["rank"], 1)
        self.assertEqual(top2[1]["player_no"], acc_b["player_no"])
        self.assertEqual(top2[1]["rank"], 2)

    def test_v2_me_endpoint_fields(self):
        t0 = 1700000000.0
        tok, acc = self._create_player("me_p", "MeP", t=t0)
        self.store.q("UPDATE accounts SET vs_rating=1050.5, vs_wins=3, vs_losses=1, vs_quits=1 WHERE id=?", (acc["id"],))

        with patch("server.now", return_value=t0):
            me = self.store.me_v2(f"Bearer {tok}")
        self.assertEqual(me["vs_rating"], 1050.5)
        self.assertEqual(me["vs_wins"], 3)
        self.assertEqual(me["vs_losses"], 1)
        self.assertEqual(me["vs_quits"], 1)

    def test_v2_vs_history(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("hist_h", "HostHist", t=t0)
        tok_g, acc_g = self._create_player("hist_g", "GuestHist", t=t0)

        mid1 = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_h1", t0)
        with patch("server.now", return_value=t0 + 10):
            self.store.vs_result({"match_id": mid1, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0}, auth=f"Bearer {tok_h}")
            self.store.vs_result({"match_id": mid1, "won": False, "my_hp": 0, "opp_hp": 5000, "rounds_won": 0, "rounds_lost": 2}, auth=f"Bearer {tok_g}")

        mid2 = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_h2", t0 + 100)
        with patch("server.now", return_value=t0 + 110):
            self.store.vs_result({"match_id": mid2, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0}, auth=f"Bearer {tok_h}")
            try:
                self.store.vs_result({"match_id": mid2, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0}, auth=f"Bearer {tok_g}")
            except ApiError:
                pass

        with patch("server.now", return_value=t0 + 120):
            hist = self.store.vs_history(auth=f"Bearer {tok_h}")
        matches = hist["matches"]
        self.assertEqual(len(matches), 2)
        self.assertEqual(matches[0]["id"], mid2)
        self.assertEqual(matches[0]["result"], "disputed")
        self.assertEqual(matches[0]["opponent_no"], acc_g["player_no"])
        self.assertIn("GuestHist", matches[0]["opponent_name"])
        self.assertIn("T", matches[0]["date"])

        self.assertEqual(matches[1]["id"], mid1)
        self.assertEqual(matches[1]["result"], "win")
        self.assertGreater(matches[1]["rating_change"], 0)

    def test_retention_cleans_old_vs_matches_and_logs(self):
        import vs_ws
        vs_ws.HUB.store = self.store
        t0 = 1700000000.0
        mid_old = self.store.create_vs_match(1, 2, "r_old", t0 - 200 * 86400)
        self.store.q("UPDATE vs_matches SET ended_at=? WHERE id=?", (t0 - 200 * 86400 + 60, mid_old))
        mid_new = self.store.create_vs_match(1, 2, "r_new", t0 - 50 * 86400)

        logs_dir = vs_ws.HUB.get_logs_dir()
        os.makedirs(logs_dir, exist_ok=True)
        old_log = os.path.join(logs_dir, f"{mid_old}.log")
        new_log = os.path.join(logs_dir, f"{mid_new}.log")
        with open(old_log, "w") as f:
            f.write("old log\n")
        with open(new_log, "w") as f:
            f.write("new log\n")

        os.utime(old_log, (t0 - 8 * 86400, t0 - 8 * 86400))
        os.utime(new_log, (t0 - 2 * 86400, t0 - 2 * 86400))

        with patch("server.now", return_value=t0):
            self.store.cleanup_retention(180)

        self.assertIsNone(self.store.q("SELECT id FROM vs_matches WHERE id=?", (mid_old,)).fetchone())
        self.assertIsNotNone(self.store.q("SELECT id FROM vs_matches WHERE id=?", (mid_new,)).fetchone())
        self.assertFalse(os.path.exists(old_log))
        self.assertTrue(os.path.exists(new_log))
        if os.path.exists(new_log):
            os.remove(new_log)

    def test_admin_vs_matches_and_actions(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("adm_h", "HostAdm", t=t0)
        tok_g, acc_g = self._create_player("adm_g", "GuestAdm", t=t0)

        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_adm", t0)
        with patch("server.now", return_value=t0 + 10):
            self.store.vs_result({"match_id": mid, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0}, auth=f"Bearer {tok_h}")
            try:
                self.store.vs_result({"match_id": mid, "won": True, "my_hp": 5000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0}, auth=f"Bearer {tok_g}")
            except ApiError:
                pass

        admin_res = self.store.admin_vs_matches()
        self.assertTrue(admin_res["ok"])
        found = [m for m in admin_res["matches"] if m["id"] == mid]
        self.assertEqual(len(found), 1)
        self.assertEqual(found[0]["status"], "disputed")
        self.assertTrue(found[0]["dispute_flag"])

        mid_norm = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_norm", t0 + 50)
        with self.assertRaises(ApiError):
            self.store.admin_vs_match_action({"match_id": mid_norm, "action": "award", "side": "host"}, admin="superadmin")

        act_res = self.store.admin_vs_match_action({"match_id": mid, "action": "award", "side": "guest"}, admin="superadmin")
        self.assertTrue(act_res["ok"])
        self.assertEqual(act_res["status"], "rated")
        self.assertEqual(act_res["winner_no"], acc_g["player_no"])

        m = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
        self.assertEqual(m["status"], "rated")
        self.assertEqual(m["winner_no"], acc_g["player_no"])

        revs = self.store.q("SELECT * FROM vs_rating_events WHERE match_id=?", (mid,)).fetchall()
        self.assertEqual(len(revs), 2)

        alog = self.store.q("SELECT * FROM admin_log WHERE action='vs_match_award'").fetchone()
        self.assertIsNotNone(alog)
        self.assertEqual(alog["admin"], "superadmin")
        self.assertEqual(alog["target"], str(mid))

        mid2 = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_adm2", t0 + 200)
        self.store.q("UPDATE vs_matches SET status='disputed' WHERE id=?", (mid2,))
        act_nc = self.store.admin_vs_match_action({"match_id": mid2, "action": "no_contest"}, admin="superadmin")
        self.assertEqual(act_nc["status"], "no_contest")
        m2 = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid2,)).fetchone()
        self.assertEqual(m2["status"], "no_contest")
        self.assertIsNone(m2["winner_no"])
        alog_nc = self.store.q("SELECT * FROM admin_log WHERE action='vs_match_no_contest'").fetchone()
        self.assertIsNotNone(alog_nc)

    def test_http_endpoints_wire(self):
        from http.server import ThreadingHTTPServer
        from http.client import HTTPConnection

        t0 = time.time()
        tok_h, acc_h = self._create_player("http_h", "HostHTTP", t=t0)
        tok_g, acc_g = self._create_player("http_g", "GuestHTTP", t=t0)
        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_http", t0)

        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            conn = HTTPConnection("127.0.0.1", port)

            body_h = json.dumps({
                "match_id": mid,
                "won": True,
                "my_hp": 5000,
                "opp_hp": 0,
                "rounds_won": 2,
                "rounds_lost": 0,
            }).encode()
            conn.request("POST", "/v2/vs/result", body_h, {
                "Content-Type": "application/json",
                "Authorization": f"Bearer {tok_h}",
            })
            r = conn.getresponse()
            self.assertEqual(r.status, 200)
            res = json.loads(r.read())
            self.assertEqual(res["status"], "live")

            conn.request("GET", "/v2/vs/leaderboard")
            r_lb = conn.getresponse()
            self.assertEqual(r_lb.status, 200)
            res_lb = json.loads(r_lb.read())
            self.assertIn("top", res_lb)

            conn.request("GET", "/v2/vs/history", headers={"Authorization": f"Bearer {tok_h}"})
            r_hist = conn.getresponse()
            self.assertEqual(r_hist.status, 200)
            res_hist = json.loads(r_hist.read())
            self.assertIn("matches", res_hist)
            self.assertEqual(len(res_hist["matches"]), 1)

            conn.request("GET", "/admin/api/vs/matches")
            r_adm = conn.getresponse()
            self.assertEqual(r_adm.status, 200)
            res_adm = json.loads(r_adm.read())
            self.assertIn("matches", res_adm)
        finally:
            http_srv.shutdown()
            http_srv.server_close()

    def test_fought_vs_match_definition_and_constant(self):
        from server import VS_FOUGHT_FRAMES, is_vs_match_fought
        self.assertEqual(VS_FOUGHT_FRAMES, 300)
        self.assertFalse(is_vs_match_fought(299, 300))
        self.assertFalse(is_vs_match_fought(300, 299))
        self.assertTrue(is_vs_match_fought(300, 300))
        self.assertTrue(is_vs_match_fought(500, 400))
        self.assertFalse(is_vs_match_fought(None, 300))
        self.assertFalse(is_vs_match_fought(300, None))
        self.assertFalse(is_vs_match_fought(None, None))
        self.assertFalse(self.store.is_vs_match_fought(None, None))
        self.assertTrue(self.store.is_vs_match_fought(300, 300))

    def test_sweep_no_contest_fought_quit_counts_and_flags(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("q_h", "HostQuit", t=t0)
        tok_g, acc_g = self._create_player("q_g", "GuestQuit", t=t0)

        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_quit", t0)
        self.store.q(
            """
            UPDATE vs_matches
            SET ended_at=?, dropped_no=?, host_frames=350, guest_frames=400
            WHERE id=?
            """,
            (t0 + 60, acc_g["player_no"], mid),
        )

        with patch("server.now", return_value=t0 + 200):
            res = self.store.sweep_vs_matches()
            self.assertEqual(res, 1)

        m = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
        self.assertEqual(m["status"], "no_contest")
        self.assertIsNone(m["winner_no"])

        g_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_g["id"],)).fetchone()
        self.assertEqual(g_acc["vs_quits"], 1)
        self.assertEqual(g_acc["vs_rating"], 1000.0)

        h_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_h["id"],)).fetchone()
        self.assertEqual(h_acc["vs_quits"], 0)
        self.assertEqual(h_acc["vs_rating"], 1000.0)

        revs = self.store.q("SELECT * FROM vs_rating_events WHERE match_id=?", (mid,)).fetchall()
        self.assertEqual(len(revs), 0)

        flags = self.store.q("SELECT * FROM flags WHERE account_id=?", (acc_g["id"],)).fetchall()
        self.assertEqual(len(flags), 1)
        self.assertEqual(flags[0]["kind"], "vs_quit")
        dt = json.loads(flags[0]["detail"])
        self.assertEqual(dt.get("match_id"), mid)
        self.assertEqual(flags[0]["reviewed"], 0)

        h_flags = self.store.q("SELECT * FROM flags WHERE account_id=?", (acc_h["id"],)).fetchall()
        self.assertEqual(len(h_flags), 0)

    def test_sweep_no_contest_unfought_quit_changes_nothing(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("uq_h", "HostUnfought", t=t0)
        tok_g, acc_g = self._create_player("uq_g", "GuestUnfought", t=t0)

        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_unfought", t0)
        self.store.q(
            """
            UPDATE vs_matches
            SET ended_at=?, dropped_no=?, host_frames=10, guest_frames=5
            WHERE id=?
            """,
            (t0 + 30, acc_g["player_no"], mid),
        )

        with patch("server.now", return_value=t0 + 200):
            res = self.store.sweep_vs_matches()
            self.assertEqual(res, 1)

        m = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
        self.assertEqual(m["status"], "no_contest")

        g_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_g["id"],)).fetchone()
        self.assertEqual(g_acc["vs_quits"], 0)
        flags = self.store.q("SELECT * FROM flags WHERE account_id=?", (acc_g["id"],)).fetchall()
        self.assertEqual(len(flags), 0)

    def test_sweep_no_contest_old_rows_null_frames_handled(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("null_h", "HostNull", t=t0)
        tok_g, acc_g = self._create_player("null_g", "GuestNull", t=t0)

        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_null", t0)
        self.store.q(
            """
            UPDATE vs_matches
            SET ended_at=?, dropped_no=?, host_frames=NULL, guest_frames=NULL
            WHERE id=?
            """,
            (t0 + 30, acc_g["player_no"], mid),
        )

        with patch("server.now", return_value=t0 + 200):
            res = self.store.sweep_vs_matches()
            self.assertEqual(res, 1)

        m = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
        self.assertEqual(m["status"], "no_contest")
        g_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_g["id"],)).fetchone()
        self.assertEqual(g_acc["vs_quits"], 0)
        flags = self.store.q("SELECT * FROM flags WHERE account_id=?", (acc_g["id"],)).fetchall()
        self.assertEqual(len(flags), 0)

    def test_sweep_dropper_reported_changes_nothing(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("dr_h", "HostDR", t=t0)
        tok_g, acc_g = self._create_player("dr_g", "GuestDR", t=t0)

        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_dr", t0)
        report = json.dumps({"won": False, "my_hp": 0, "opp_hp": 3000, "rounds_won": 0, "rounds_lost": 2})
        self.store.q(
            """
            UPDATE vs_matches
            SET ended_at=?, dropped_no=?, guest_report=?, host_frames=350, guest_frames=350
            WHERE id=?
            """,
            (t0 + 30, acc_g["player_no"], report, mid),
        )

        with patch("server.now", return_value=t0 + 200):
            res = self.store.sweep_vs_matches()
            self.assertEqual(res, 1)

        m = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
        self.assertEqual(m["status"], "no_contest")
        g_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_g["id"],)).fetchone()
        self.assertEqual(g_acc["vs_quits"], 0)
        flags = self.store.q("SELECT * FROM flags WHERE account_id=?", (acc_g["id"],)).fetchall()
        self.assertEqual(len(flags), 0)

    def test_reported_matches_remain_unchanged(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("rep_h", "HostRep", t=t0)
        tok_g, acc_g = self._create_player("rep_g", "GuestRep", t=t0)

        mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_rep", t0)
        self.store.record_vs_match_frames(mid, 350, 350)

        with patch("server.now", return_value=t0 + 10):
            self.store.vs_result({"match_id": mid, "won": True, "my_hp": 3000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0}, auth=f"Bearer {tok_h}")
            res = self.store.vs_result({"match_id": mid, "won": False, "my_hp": 0, "opp_hp": 3000, "rounds_won": 0, "rounds_lost": 2}, auth=f"Bearer {tok_g}")

        self.assertEqual(res["status"], "rated")
        m = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
        self.assertEqual(m["status"], "rated")
        self.assertEqual(m["winner_no"], acc_h["player_no"])
        self.assertEqual(m["host_frames"], 350)
        self.assertEqual(m["guest_frames"], 350)

        h_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_h["id"],)).fetchone()
        g_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_g["id"],)).fetchone()
        self.assertEqual(h_acc["vs_quits"], 0)
        self.assertEqual(g_acc["vs_quits"], 0)

    def test_5_vs_quits_in_7_days_flag_rule(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("fq_h", "HostFQ", t=t0)
        tok_g, acc_g = self._create_player("fq_g", "GuestFQ", t=t0)

        for i in range(4):
            mid = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], f"room_fq_{i}", t0 + i * 300)
            self.store.q(
                """
                UPDATE vs_matches
                SET ended_at=?, dropped_no=?, host_frames=350, guest_frames=350
                WHERE id=?
                """,
                (t0 + i * 300 + 60, acc_g["player_no"], mid),
            )
            with patch("server.now", return_value=t0 + i * 300 + 200):
                self.store.sweep_vs_matches()

        g_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_g["id"],)).fetchone()
        self.assertEqual(g_acc["vs_quits"], 4)
        flags = self.store.q("SELECT * FROM flags WHERE account_id=? AND kind='vs_quit'", (acc_g["id"],)).fetchall()
        self.assertEqual(len(flags), 4)
        rule_flags = self.store.q("SELECT * FROM flags WHERE account_id=? AND kind IN ('vs_quits', 'excessive_vs_quits')", (acc_g["id"],)).fetchall()
        self.assertEqual(len(rule_flags), 0)

        mid5 = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_fq_4", t0 + 1500)
        self.store.q(
            """
            UPDATE vs_matches
            SET ended_at=?, dropped_no=?, host_frames=350, guest_frames=350
            WHERE id=?
            """,
            (t0 + 1560, acc_g["player_no"], mid5),
        )
        with patch("server.now", return_value=t0 + 1700):
            self.store.sweep_vs_matches()

        g_acc5 = self.store.q("SELECT * FROM accounts WHERE id=?", (acc_g["id"],)).fetchone()
        self.assertEqual(g_acc5["vs_quits"], 5)
        flags5 = self.store.q("SELECT * FROM flags WHERE account_id=? AND kind='vs_quit'", (acc_g["id"],)).fetchall()
        self.assertEqual(len(flags5), 5)
        rule_flags5 = self.store.q("SELECT * FROM flags WHERE account_id=? AND kind IN ('vs_quits', 'excessive_vs_quits')", (acc_g["id"],)).fetchall()
        self.assertEqual(len(rule_flags5), 1)
        self.assertEqual(rule_flags5[0]["reviewed"], 0)
        dt = json.loads(rule_flags5[0]["detail"])
        self.assertEqual(dt.get("threshold"), 5)

        admin_fl = self.store.admin_flags()
        self.assertTrue(admin_fl["ok"])
        g_in_queue = [g for g in admin_fl["grouped"] if g["account_id"] == acc_g["id"]]
        self.assertEqual(len(g_in_queue), 1)
        self.assertGreaterEqual(g_in_queue[0]["unreviewed_count"], 5)

        filtered = self.store.admin_flags(kind="vs_quits")
        self.assertTrue(any(f["account_id"] == acc_g["id"] for f in filtered["flags"]))

    def test_admin_vs_section_shows_frames_and_quit_marker(self):
        t0 = 1700000000.0
        tok_h, acc_h = self._create_player("adm_frames_h", "HostAF", t=t0)
        tok_g, acc_g = self._create_player("adm_frames_g", "GuestAF", t=t0)

        mid1 = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_af1", t0)
        self.store.q(
            """
            UPDATE vs_matches
            SET ended_at=?, dropped_no=?, host_frames=320, guest_frames=450, status='no_contest'
            WHERE id=?
            """,
            (t0 + 60, acc_g["player_no"], mid1),
        )
        self.store.write_flag(acc_g["id"], "vs_quit", {"match_id": mid1})

        mid2 = self.store.create_vs_match(acc_h["player_no"], acc_g["player_no"], "room_af2", t0 + 200)
        self.store.q(
            """
            UPDATE vs_matches
            SET ended_at=?, host_frames=500, guest_frames=510, status='rated', winner_no=?
            WHERE id=?
            """,
            (t0 + 260, acc_h["player_no"], mid2),
        )

        res = self.store.admin_vs_matches()
        self.assertTrue(res["ok"])
        m1 = next(m for m in res["matches"] if m["id"] == mid1)
        self.assertEqual(m1["host_frames"], 320)
        self.assertEqual(m1["guest_frames"], 450)
        self.assertTrue(m1["quit"])

        m2 = next(m for m in res["matches"] if m["id"] == mid2)
        self.assertEqual(m2["host_frames"], 500)
        self.assertEqual(m2["guest_frames"], 510)
        self.assertFalse(m2["quit"])

    def test_admin_account_profile_shows_vs_quits(self):
        t0 = 1700000000.0
        tok, acc = self._create_player("prof_q", "ProfileQ", t=t0)
        self.store.q("UPDATE accounts SET vs_quits=7 WHERE id=?", (acc["id"],))

        prof = self.store.admin_account(acc["id"])
        self.assertEqual(prof["vs_quits"], 7)
        self.assertEqual(prof["account"]["vs_quits"], 7)


class TestNewsAndClientUpdate(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.NamedTemporaryFile(delete=False, suffix=".db")
        self.tmp.close()
        self.db_path = self.tmp.name
        self.store = None

    def tearDown(self):
        import shutil
        if self.store is not None:
            self.store.db.close()
            self.store = None
        for path in (self.db_path, f"{self.db_path}-wal", f"{self.db_path}-shm"):
            if os.path.exists(path):
                try:
                    os.remove(path)
                except OSError:
                    pass
        logs_dir = os.path.join(os.path.dirname(self.db_path), "vs_logs")
        if os.path.isdir(logs_dir):
            shutil.rmtree(logs_dir, ignore_errors=True)

    def test_message_and_client_update_validation(self):
        self.store = Store(self.db_path)
        # 1. Title validation (1..60 chars)
        with self.assertRaises(ApiError) as cm:
            self.store.admin_message_create({"kind": "news", "title": ""})
        self.assertEqual(cm.exception.status, 400)
        self.assertIn("title", cm.exception.message)

        with self.assertRaises(ApiError) as cm:
            self.store.admin_message_create({"kind": "news", "title": "A" * 61})
        self.assertEqual(cm.exception.status, 400)

        msg = self.store.admin_message_create({"kind": "news", "title": "A" * 60})
        self.assertTrue(msg.get("ok"))

        # 2. Kind validation ('news' or 'update')
        with self.assertRaises(ApiError) as cm:
            self.store.admin_message_create({"kind": "announcement", "title": "Valid Title"})
        self.assertEqual(cm.exception.status, 400)
        self.assertIn("kind", cm.exception.message)

        # 3. Body validation (0..600 chars)
        with self.assertRaises(ApiError) as cm:
            self.store.admin_message_create({"kind": "news", "title": "Valid Title", "body": "B" * 601})
        self.assertEqual(cm.exception.status, 400)

        # 4. Link URL validation (http/https, no spaces, max 300)
        with self.assertRaises(ApiError) as cm:
            self.store.admin_message_create({"kind": "news", "title": "T", "link_url": "ftp://example.com"})
        self.assertEqual(cm.exception.status, 400)
        self.assertIn("link_url", cm.exception.message)

        with self.assertRaises(ApiError) as cm:
            self.store.admin_message_create({"kind": "news", "title": "T", "link_url": "https://example.com/bad url"})
        self.assertEqual(cm.exception.status, 400)

        with self.assertRaises(ApiError) as cm:
            self.store.admin_message_create({"kind": "news", "title": "T", "link_url": "https://" + "x" * 293})
        self.assertEqual(cm.exception.status, 400)

        # Link label max 24
        with self.assertRaises(ApiError) as cm:
            self.store.admin_message_create({"kind": "news", "title": "T", "link_label": "L" * 25})
        self.assertEqual(cm.exception.status, 400)

        # 5. Build bounds (min_build <= max_build, non-negative)
        with self.assertRaises(ApiError) as cm:
            self.store.admin_message_create({"kind": "news", "title": "T", "min_build": 10, "max_build": 5})
        self.assertEqual(cm.exception.status, 400)
        self.assertIn("min_build", cm.exception.message)

        with self.assertRaises(ApiError) as cm:
            self.store.admin_message_create({"kind": "news", "title": "T", "min_build": -2})
        self.assertEqual(cm.exception.status, 400)

        # 6. Schedule bounds (starts_at <= ends_at)
        with self.assertRaises(ApiError) as cm:
            self.store.admin_message_create({"kind": "news", "title": "T", "starts_at": 2000.0, "ends_at": 1000.0})
        self.assertEqual(cm.exception.status, 400)
        self.assertIn("starts_at", cm.exception.message)

        # 7. Client update settings validation
        # client_min_build > client_latest_build
        with self.assertRaises(ApiError) as cm:
            self.store.set_client_update_settings({"client_min_build": 10, "client_latest_build": 5})
        self.assertEqual(cm.exception.status, 400)
        self.assertIn("client_min_build", cm.exception.message)

        # Bad update url
        with self.assertRaises(ApiError) as cm:
            self.store.set_client_update_settings({"client_update_url": "javascript:alert(1)"})
        self.assertEqual(cm.exception.status, 400)

        with self.assertRaises(ApiError) as cm:
            self.store.set_client_update_settings({"client_update_url": "http://foo bar.com"})
        self.assertEqual(cm.exception.status, 400)

        # Text max 300
        with self.assertRaises(ApiError) as cm:
            self.store.set_client_update_settings({"client_update_text": "T" * 301})
        self.assertEqual(cm.exception.status, 400)

    def test_schedule_and_build_filtering_with_fake_clock(self):
        self.store = Store(self.db_path)
        # Using fake clock at t=1000.0
        with patch("server.now", return_value=1000.0):
            # Msg 1: Future schedule (starts at 1100) -> not included
            self.store.admin_message_create({
                "kind": "news", "title": "Future News", "starts_at": 1100.0, "ends_at": 1200.0
            })
            # Msg 2: Past schedule (ended at 900) -> not included
            self.store.admin_message_create({
                "kind": "news", "title": "Past News", "starts_at": 800.0, "ends_at": 900.0
            })
            # Msg 3: Active schedule (starts 900, ends 1100) -> included
            self.store.admin_message_create({
                "kind": "news", "title": "Active News", "starts_at": 900.0, "ends_at": 1100.0
            })
            # Msg 4: Build range 10..20 -> included only for build in [10, 20]
            self.store.admin_message_create({
                "kind": "update", "title": "Build 10-20 Update", "min_build": 10, "max_build": 20
            })
            # Msg 5: Inactive (active=0) -> not included
            self.store.admin_message_create({
                "kind": "news", "title": "Disabled News", "active": 0
            })

            # Check with build=5: Active News only (Build 10-20 requires >= 10)
            res_b5 = self.store.get_news_v2(5)
            titles_b5 = [m["title"] for m in res_b5["messages"]]
            self.assertIn("Active News", titles_b5)
            self.assertNotIn("Build 10-20 Update", titles_b5)
            self.assertNotIn("Future News", titles_b5)
            self.assertNotIn("Past News", titles_b5)
            self.assertNotIn("Disabled News", titles_b5)

            # Check with build=15: Both Active News and Build 10-20 Update included
            res_b15 = self.store.get_news_v2(15)
            titles_b15 = [m["title"] for m in res_b15["messages"]]
            self.assertIn("Active News", titles_b15)
            self.assertIn("Build 10-20 Update", titles_b15)

            # Check with build=25: Active News only (Build 10-20 has max 20)
            res_b25 = self.store.get_news_v2(25)
            titles_b25 = [m["title"] for m in res_b25["messages"]]
            self.assertIn("Active News", titles_b25)
            self.assertNotIn("Build 10-20 Update", titles_b25)

        # Advance fake clock to 1150.0
        with patch("server.now", return_value=1150.0):
            res_later = self.store.get_news_v2(15)
            titles_later = [m["title"] for m in res_later["messages"]]
            # Future News has started (starts 1100, ends 1200) -> now included!
            self.assertIn("Future News", titles_later)
            # Active News has expired (ended 1100) -> no longer included!
            self.assertNotIn("Active News", titles_later)

    def test_newest_first_and_20_cap(self):
        self.store = Store(self.db_path)
        with patch("server.now", return_value=1000.0):
            for i in range(1, 26):
                self.store.admin_message_create({"kind": "news", "title": f"Message {i}"})

            res = self.store.get_news_v2(0)
            messages = res["messages"]
            self.assertEqual(len(messages), 20)
            self.assertEqual(messages[0]["title"], "Message 25")
            self.assertEqual(messages[19]["title"], "Message 6")

    def test_available_and_required_flags(self):
        self.store = Store(self.db_path)
        # Default settings: latest=0, min=0 -> both available and required are false
        res0 = self.store.get_news_v2(0)
        self.assertFalse(res0["update"]["available"])
        self.assertFalse(res0["update"]["required"])

        # Configure latest_build=20, min_build=10
        self.store.set_client_update_settings({
            "client_latest_build": 20,
            "client_min_build": 10,
            "client_update_url": "https://example.com/download",
            "client_update_text": "Please upgrade",
        })

        # Build 5 < 10: both available and required
        res5 = self.store.get_news_v2(5)
        self.assertTrue(res5["update"]["available"])
        self.assertTrue(res5["update"]["required"])
        self.assertEqual(res5["update"]["url"], "https://example.com/download")
        self.assertEqual(res5["update"]["text"], "Please upgrade")

        # Build 10: available (10 < 20), not required (10 not < 10)
        res10 = self.store.get_news_v2(10)
        self.assertTrue(res10["update"]["available"])
        self.assertFalse(res10["update"]["required"])

        # Build 20: neither available nor required
        res20 = self.store.get_news_v2(20)
        self.assertFalse(res20["update"]["available"])
        self.assertFalse(res20["update"]["required"])

        # Build 25: neither
        res25 = self.store.get_news_v2(25)
        self.assertFalse(res25["update"]["available"])
        self.assertFalse(res25["update"]["required"])

        # Missing or bad build counts as 0 -> both available and required
        res_none = self.store.get_news_v2(None)
        self.assertTrue(res_none["update"]["available"])
        self.assertTrue(res_none["update"]["required"])

        res_bad = self.store.get_news_v2("not_a_number")
        self.assertTrue(res_bad["update"]["available"])
        self.assertTrue(res_bad["update"]["required"])

    def _http_req(self, port, method, path, body=None, headers=None):
        from http.client import HTTPConnection
        conn = HTTPConnection("127.0.0.1", port)
        try:
            conn.request(method, path, body, headers or {})
            resp = conn.getresponse()
            data = resp.read()
            return resp.status, resp.headers, data
        finally:
            conn.close()

    def test_426_update_gate(self):
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        self.store.set_client_update_settings({
            "client_latest_build": 20,
            "client_min_build": 10,
            "client_update_url": "https://tekken.games/update",
            "client_update_text": "Update required to fight online",
        })

        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            # Endpoints: /v2/fight/start, /v2/fight/end, /v2/vs/result, and VS socket (/v2/vs/ws)
            endpoints = [
                ("POST", "/v2/fight/start"),
                ("POST", "/v2/fight/end"),
                ("POST", "/v2/vs/result"),
                ("GET", "/v2/vs/ws"),
            ]

            for method, ep in endpoints:
                # 1. Blocked via query param ?build=5
                status, _, data = self._http_req(port, method, f"{ep}?build=5", b"{}" if method == "POST" else None)
                self.assertEqual(status, 426, f"{method} {ep}?build=5 expected 426, got {status}")
                body = json.loads(data.decode())
                self.assertEqual(body.get("error"), "update_required")
                self.assertEqual(body.get("text"), "Update required to fight online")
                self.assertEqual(body.get("url"), "https://tekken.games/update")

                # 2. Blocked via header X-Client-Build: 5
                status, _, data = self._http_req(port, method, ep, b"{}" if method == "POST" else None, headers={"X-Client-Build": "5"})
                self.assertEqual(status, 426, f"{method} {ep} with X-Client-Build: 5 expected 426")
                body = json.loads(data.decode())
                self.assertEqual(body.get("error"), "update_required")

                # 3. NOT blocked when build >= client_min_build (e.g. 10)
                status, _, _ = self._http_req(port, method, f"{ep}?build=10", b"{}" if method == "POST" else None)
                self.assertNotEqual(status, 426, f"{method} {ep}?build=10 should not be 426")

                status, _, _ = self._http_req(port, method, ep, b"{}" if method == "POST" else None, headers={"X-Client-Build": "10"})
                self.assertNotEqual(status, 426, f"{method} {ep} with X-Client-Build: 10 should not be 426")

                # 4. NOT blocked without any build value (old clients)
                status, _, _ = self._http_req(port, method, ep, b"{}" if method == "POST" else None)
                self.assertNotEqual(status, 426, f"{method} {ep} without build should not be 426")

            # Public GET /v2/news should work via HTTP
            status, _, data = self._http_req(port, "GET", "/v2/news?build=5")
            self.assertEqual(status, 200)
            data_json = json.loads(data.decode())
            self.assertIn("messages", data_json)
            self.assertIn("update", data_json)
            self.assertTrue(data_json["update"]["required"])
        finally:
            http_srv.shutdown()
            http_srv.server_close()

    def test_v2_me_motd_fallback(self):
        self.store = Store(self.db_path)
        with patch("server.now", return_value=1000.0):
            # Register a player account
            acc = self.store.auth_device({"device": "0123456789abcdef" * 4, "name": "JinKazama"}, ip="127.0.0.1")
            auth = f"Bearer {acc['token']}"

            # 1. No motd setting and no messages -> motd is ""
            me = self.store.me_v2(auth)
            self.assertEqual(me["motd"], "")

            # 2. Add an active news message -> /v2/me returns its title
            self.store.admin_message_create({"kind": "news", "title": "Welcome to Tekken Server!"})
            me = self.store.me_v2(auth)
            self.assertEqual(me["motd"], "Welcome to Tekken Server!")

            # 3. Add an active update message -> /v2/me still returns news message title
            self.store.admin_message_create({"kind": "update", "title": "Update 1.1 Available"})
            me = self.store.me_v2(auth)
            self.assertEqual(me["motd"], "Welcome to Tekken Server!")

            # 4. Add a newer active news message -> /v2/me returns newer title
            self.store.admin_message_create({"kind": "news", "title": "Weekend Ranked Bonus Active"})
            me = self.store.me_v2(auth)
            self.assertEqual(me["motd"], "Weekend Ranked Bonus Active")

            # 5. Add a future news message -> ignored
            self.store.admin_message_create({"kind": "news", "title": "Future News", "starts_at": 1500.0})
            me = self.store.me_v2(auth)
            self.assertEqual(me["motd"], "Weekend Ranked Bonus Active")

            # 6. Set explicit motd in settings -> overrides news title
            self.store.set_motd("Global announcement: Server reboot at midnight")
            me = self.store.me_v2(auth)
            self.assertEqual(me["motd"], "Global announcement: Server reboot at midnight")

            # 7. Clear motd in settings -> falls back to newest active news message
            self.store.set_motd("")
            me = self.store.me_v2(auth)
            self.assertEqual(me["motd"], "Weekend Ranked Bonus Active")

    def test_admin_routes_auth_and_admin_log(self):
        from http.server import ThreadingHTTPServer

        self.store = Store(self.db_path)
        self.store.add_admin("superadmin", "P@ssw0rd123!")

        http_srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.store, False, admin_remote=True))
        port = http_srv.server_address[1]
        t_srv = threading.Thread(target=http_srv.serve_forever, daemon=True)
        t_srv.start()

        try:
            # 1. Unauthenticated requests to admin API fail with 401
            status, _, _ = self._http_req(port, "GET", "/admin/api/messages")
            self.assertEqual(status, 401)

            status, _, _ = self._http_req(port, "GET", "/admin/api/client-update")
            self.assertEqual(status, 401)

            # 2. Authenticate
            login_body = json.dumps({"name": "superadmin", "password": "P@ssw0rd123!"}).encode()
            status, resp_headers, data = self._http_req(port, "POST", "/admin/api/login", login_body, {"Content-Type": "application/json"})
            self.assertEqual(status, 200)
            cookie = resp_headers.get("Set-Cookie").split(";")[0]

            admin_headers = {
                "Cookie": cookie,
                "Content-Type": "application/json",
                "X-Admin": "1",
            }

            # 3. POST /admin/api/message/create without X-Admin returns 403
            msg_payload = json.dumps({"kind": "news", "title": "Admin Created Message"}).encode()
            status, _, _ = self._http_req(port, "POST", "/admin/api/message/create", msg_payload, {"Cookie": cookie, "Content-Type": "application/json"})
            self.assertEqual(status, 403)

            # 4. POST /admin/api/message/create with auth & X-Admin succeeds and writes admin_log
            with patch("server.now", return_value=1000.0):
                status, _, data = self._http_req(port, "POST", "/admin/api/message/create", msg_payload, admin_headers)
                self.assertEqual(status, 200)
                res_create = json.loads(data.decode())
                self.assertTrue(res_create.get("ok"))
                msg_id = res_create["id"]

                # Verify admin_log entry
                log_row = self.store.q(
                    "SELECT * FROM admin_log WHERE action='message_create' AND target=? ORDER BY id DESC",
                    (str(msg_id),),
                ).fetchone()
                self.assertIsNotNone(log_row)
                self.assertEqual(log_row["admin"], "superadmin")

                # 5. GET /admin/api/messages returns message with computed status 'live'
                status, _, data = self._http_req(port, "GET", "/admin/api/messages", headers={"Cookie": cookie})
                self.assertEqual(status, 200)
                msgs_data = json.loads(data.decode())
                self.assertEqual(len(msgs_data["messages"]), 1)
                self.assertEqual(msgs_data["messages"][0]["status"], "live")

                # 6. POST /admin/api/message/update updates fields and writes admin_log
                update_payload = json.dumps({"id": msg_id, "title": "Updated Title", "body": "Updated Body"}).encode()
                status, _, _ = self._http_req(port, "POST", "/admin/api/message/update", update_payload, admin_headers)
                self.assertEqual(status, 200)
                log_up = self.store.q(
                    "SELECT * FROM admin_log WHERE action='message_update' AND target=? ORDER BY id DESC",
                    (str(msg_id),),
                ).fetchone()
                self.assertIsNotNone(log_up)

                # 7. POST /admin/api/message/end sets active=0 and writes admin_log
                end_payload = json.dumps({"id": msg_id}).encode()
                status, _, _ = self._http_req(port, "POST", "/admin/api/message/end", end_payload, admin_headers)
                self.assertEqual(status, 200)
                row_end = self.store.q("SELECT active FROM messages WHERE id=?", (msg_id,)).fetchone()
                self.assertEqual(row_end["active"], 0)
                log_end = self.store.q(
                    "SELECT * FROM admin_log WHERE action='message_end' AND target=? ORDER BY id DESC",
                    (str(msg_id),),
                ).fetchone()
                self.assertIsNotNone(log_end)

                # Status in GET /admin/api/messages is now 'off'
                status, _, data = self._http_req(port, "GET", "/admin/api/messages", headers={"Cookie": cookie})
                msgs_data2 = json.loads(data.decode())
                self.assertEqual(msgs_data2["messages"][0]["status"], "off")

                # 8. POST /admin/api/client-update sets settings and writes admin_log
                cu_payload = json.dumps({
                    "client_latest_build": 30,
                    "client_min_build": 25,
                    "client_update_url": "https://example.com/update30",
                    "client_update_text": "Please update to 30",
                }).encode()
                status, _, _ = self._http_req(port, "POST", "/admin/api/client-update", cu_payload, admin_headers)
                self.assertEqual(status, 200)
                log_cu = self.store.q(
                    "SELECT * FROM admin_log WHERE action='client_update' ORDER BY id DESC"
                ).fetchone()
                self.assertIsNotNone(log_cu)
                self.assertEqual(log_cu["admin"], "superadmin")

                # GET /admin/api/client-update returns settings
                status, _, data = self._http_req(port, "GET", "/admin/api/client-update", headers={"Cookie": cookie})
                cu_resp = json.loads(data.decode())
                self.assertEqual(cu_resp["client_latest_build"], 30)
                self.assertEqual(cu_resp["client_min_build"], 25)

                # 9. POST /admin/api/message/delete removes row and writes admin_log
                del_payload = json.dumps({"id": msg_id, "confirm": msg_id}).encode()
                status, _, _ = self._http_req(port, "POST", "/admin/api/message/delete", del_payload, admin_headers)
                self.assertEqual(status, 200)
                self.assertIsNone(self.store.q("SELECT * FROM messages WHERE id=?", (msg_id,)).fetchone())
                log_del = self.store.q(
                    "SELECT * FROM admin_log WHERE action='message_delete' AND target=? ORDER BY id DESC",
                    (str(msg_id),),
                ).fetchone()
                self.assertIsNotNone(log_del)

                # 10. GET and POST /admin/api/motd keep working
                motd_payload = json.dumps({"motd": "Active MOTD"}).encode()
                status, _, _ = self._http_req(port, "POST", "/admin/api/motd", motd_payload, admin_headers)
                self.assertEqual(status, 200)

                status, _, data = self._http_req(port, "GET", "/admin/api/motd", headers={"Cookie": cookie})
                motd_resp = json.loads(data.decode())
                self.assertEqual(motd_resp["motd"], "Active MOTD")
        finally:
            http_srv.shutdown()
            http_srv.server_close()


if __name__ == "__main__":
    unittest.main()
