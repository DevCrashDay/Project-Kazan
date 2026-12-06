"""
Unit and integration tests for Dojo Cup (Weekly Tournaments) - Handoff 10.
"""

import collections
import datetime
import hashlib
import json
import os
import sqlite3
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

# Ensure tekken-server directory is on sys.path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import server
from server import Store, ApiError, now
import cup_time
import bracket


class TestDojoCup(unittest.TestCase):
    # Friday 2026-11-06 17:00 UTC == 18:00 Europe/Berlin
    T_FREEZE = datetime.datetime(2026, 11, 6, 17, 0, 0, tzinfo=datetime.timezone.utc).timestamp()

    def setUp(self):
        self.tmp = tempfile.NamedTemporaryFile(delete=False, suffix=".db")
        self.tmp.close()
        self.db_path = self.tmp.name
        self.store = Store(self.db_path)
        self.ip_counter = 1

    def tearDown(self):
        if self.store is not None:
            self.store.db.close()
            self.store = None
        for path in (self.db_path, f"{self.db_path}-wal", f"{self.db_path}-shm"):
            if os.path.exists(path):
                try:
                    os.remove(path)
                except OSError:
                    pass

    def _create_account(self, dev_id, name="Player", days_old=10, fights=25, rating=1000.0, team_fighters=None, t=None):
        if t is None:
            t = self.T_FREEZE - 3600.0
        self.ip_counter += 1
        fake_ip = f"10.0.{self.ip_counter // 256}.{self.ip_counter % 256}"
        dev_hash_input = hashlib.sha256(dev_id.encode("utf-8")).hexdigest()
        with patch("server.now", return_value=t):
            res = self.store.auth_device({"device": dev_hash_input, "build": 100}, ip=fake_ip)
            tok = res["token"]
            acc = self.store.auth_token(tok)
            created_t = t - (days_old * 86400.0)
            self.store.q("UPDATE accounts SET created=?, name=?, rating=? WHERE id=?", (created_t, name, rating, acc["id"]))
            self.store.q("UPDATE players SET name=? WHERE id=?", (name, acc["id"]))
            self.store.q("UPDATE sessions SET expires=? WHERE account_id=?", (t + 86400.0 * 365, acc["id"]))

        if team_fighters is None:
            team_fighters = [
                {
                    "productid": "jin",
                    "name": "Jin Kazama",
                    "level": 15,
                    "hp": 100,
                    "characterInfo": {
                        "cachedInfo": {"maxHp": 100},
                        "health": {"hp": 100},
                        "progression": {"level": 15},
                    },
                },
                {
                    "productid": "kazuya",
                    "name": "Kazuya Mishima",
                    "level": 15,
                    "hp": 120,
                    "characterInfo": {
                        "cachedInfo": {"maxHp": 120},
                        "health": {"hp": 120},
                        "progression": {"level": 15},
                    },
                },
                {
                    "productid": "paul",
                    "name": "Paul Phoenix",
                    "level": 15,
                    "hp": 150,
                    "characterInfo": {
                        "cachedInfo": {"maxHp": 150},
                        "health": {"hp": 150},
                        "progression": {"level": 15},
                    },
                },
            ]

        dojo_obj = {"fighters": team_fighters}
        with patch("server.now", return_value=t):
            self.store.put_dojo({"playerId": acc["id"], "token": tok, "dojo": dojo_obj})

        # Add dummy completed fights to satisfy min_fights requirement
        for i in range(fights):
            self.store.q(
                """
                INSERT INTO fights (mode, attacker, defender, started, ended, winner, rounds_a, rounds_d, rated, status, closed)
                VALUES ('dojo', ?, 'target_dummy', ?, ?, ?, 1, 0, 1, 'ok', 1)
                """,
                (acc["id"], t - 1000 - i * 60, t - 950 - i * 60, acc["id"]),
            )

        updated_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (acc["id"],)).fetchone()
        return tok, updated_acc

    # ---- 1. Schema & default template ----
    def test_cup_schema_and_default_template(self):
        """Verify tables and default template exist."""
        tables = [r[0] for r in self.store.q("SELECT name FROM sqlite_master WHERE type='table'").fetchall()]
        self.assertIn("cup_templates", tables)
        self.assertIn("cups", tables)
        self.assertIn("cup_entries", tables)
        self.assertIn("cup_matches", tables)
        self.assertIn("cup_games", tables)
        self.assertIn("cup_optout", tables)

        # Check default template
        tpl = self.store.q("SELECT * FROM cup_templates WHERE name='Weekly Dojo Cup'").fetchone()
        self.assertIsNotNone(tpl)
        self.assertEqual(tpl["name"], "Weekly Dojo Cup")
        self.assertEqual(tpl["active"], 1)

        # PRAGMA check on fights & accounts
        f_cols = [r[1] for r in self.store.q("PRAGMA table_info(fights)").fetchall()]
        self.assertIn("cup_game", f_cols)
        a_cols = [r[1] for r in self.store.q("PRAGMA table_info(accounts)").fetchall()]
        self.assertIn("title", a_cols)
        b_cols = [r[1] for r in self.store.q("PRAGMA table_info(badges)").fetchall()]
        self.assertIn("cup_id", b_cols)

    # ---- 2. Eligibility & Rule Sets ----
    def test_eligibility_criteria_standard_and_relaxed(self):
        """Standard requires 7d + 20f. Relaxed requires 3d + 10f."""
        t = self.T_FREEZE
        # 1. Fully eligible (10d, 25f)
        _, acc1 = self._create_account("dev1", "Eligible1", days_old=10, fights=25, t=t)
        # 2. Borderline for standard (6d, 25f) -> fails standard, passes relaxed
        _, acc2 = self._create_account("dev2", "Borderline1", days_old=6, fights=25, t=t)
        # 3. Borderline fights (10d, 15f) -> fails standard, passes relaxed
        _, acc3 = self._create_account("dev3", "Borderline2", days_old=10, fights=15, t=t)
        # 4. Under relaxed (2d, 5f) -> fails both
        _, acc4 = self._create_account("dev4", "Ineligible", days_old=2, fights=5, t=t)

        ruleset = {}
        self.assertTrue(self.store._is_player_eligible(acc1, ruleset, min_days=7, min_fights=20, t=t))
        self.assertFalse(self.store._is_player_eligible(acc2, ruleset, min_days=7, min_fights=20, t=t))
        self.assertFalse(self.store._is_player_eligible(acc3, ruleset, min_days=7, min_fights=20, t=t))
        self.assertFalse(self.store._is_player_eligible(acc4, ruleset, min_days=7, min_fights=20, t=t))

        # Check relaxed
        self.assertTrue(self.store._is_player_eligible(acc2, ruleset, min_days=3, min_fights=10, t=t))
        self.assertTrue(self.store._is_player_eligible(acc3, ruleset, min_days=3, min_fights=10, t=t))
        self.assertFalse(self.store._is_player_eligible(acc4, ruleset, min_days=3, min_fights=10, t=t))

    def test_eligibility_ruleset_filters(self):
        """Rule sets: team_size, max_level, max_team_power, featured."""
        fighters_normal = [
            {"productid": "jin", "name": "Jin Kazama", "level": 10, "hp": 100, "power": 1000},
            {"productid": "kazuya", "name": "Kazuya Mishima", "level": 15, "hp": 100, "power": 1500},
            {"productid": "paul", "name": "Paul Phoenix", "level": 20, "hp": 100, "power": 2000},
        ]
        t = self.T_FREEZE
        _, acc = self._create_account("dev_rules", "PlayerRules", days_old=10, fights=25, team_fighters=fighters_normal, t=t)

        # team_size = 3 (pass), team_size = 1 (fail)
        self.assertTrue(self.store._is_player_eligible(acc, {"team_size": 3}, t=t))
        self.assertFalse(self.store._is_player_eligible(acc, {"team_size": 1}, t=t))

        # max_level = 20 (pass), max_level = 15 (fail because Paul is 20)
        self.assertTrue(self.store._is_player_eligible(acc, {"max_level": 20}, t=t))
        self.assertFalse(self.store._is_player_eligible(acc, {"max_level": 15}, t=t))

        # max_team_power: total power = 4500. Limit 5000 (pass), limit 4000 (fail)
        self.assertTrue(self.store._is_player_eligible(acc, {"max_team_power": 5000}, t=t))
        self.assertFalse(self.store._is_player_eligible(acc, {"max_team_power": 4000}, t=t))

        # featured: ["jin"] (pass), ["heihachi"] (fail)
        self.assertTrue(self.store._is_player_eligible(acc, {"featured": ["jin"]}, t=t))
        self.assertFalse(self.store._is_player_eligible(acc, {"featured": ["heihachi"]}, t=t))

    # ---- 3. Auto-Entry & Opt-Out ----
    def test_cup_optout(self):
        """Player opting out is excluded from the tournament draw."""
        tok, acc = self._create_account("dev_opt", "OptOutPlayer", days_old=10, fights=25)

        # Opt out
        with patch("server.now", return_value=self.T_FREEZE - 3600):
            res = self.store.cup_optout_v2({"optout": True, "weeks": 52}, auth=f"Bearer {tok}")
            self.assertTrue(res["opted_out"])

            # Check DB
            opt = self.store.q("SELECT * FROM cup_optout WHERE account_id=?", (acc["id"],)).fetchone()
            self.assertIsNotNone(opt)

            # Opt back in
            res2 = self.store.cup_optout_v2({"optout": False}, auth=f"Bearer {tok}")
            self.assertFalse(res2["opted_out"])
            opt2 = self.store.q("SELECT * FROM cup_optout WHERE account_id=?", (acc["id"],)).fetchone()
            self.assertIsNone(opt2)

    # ---- 4. Tournament Freeze & Cancel Under 4 Players ----
    def test_cup_cancellation_under_4_players(self):
        """If fewer than 4 players are eligible after relaxation, cup is cancelled."""
        t_freeze = self.T_FREEZE
        # Create only 3 players
        self._create_account("p1", "Player1", days_old=10, fights=25, t=t_freeze - 3600)
        self._create_account("p2", "Player2", days_old=10, fights=25, t=t_freeze - 3600)
        self._create_account("p3", "Player3", days_old=10, fights=25, t=t_freeze - 3600)

        # tick_cups before freeze creates upcoming cup
        self.store.tick_cups(t=t_freeze - 3600)
        cup = self.store.q("SELECT * FROM cups WHERE status='entry'").fetchone()
        self.assertIsNotNone(cup)

        # tick_cups at freeze
        self.store.tick_cups(t=t_freeze + 1)
        cup_cancelled = self.store.q("SELECT * FROM cups WHERE id=?", (cup["id"],)).fetchone()
        self.assertEqual(cup_cancelled["status"], "cancelled")

    # ---- 5. Tournament Draw & Byes (e.g. 5 entrants) ----
    def test_cup_draw_with_5_players_byes(self):
        """5 players: Top 3 get byes in Round 1. Only seeds 4 and 5 play."""
        t_freeze = self.T_FREEZE
        tokens = []
        accs = []
        for i in range(5):
            tok, acc = self._create_account(f"p_{i}", f"Player_{i}", days_old=10, fights=25, rating=1000.0 + (i * 50), t=t_freeze - 3600)
            tokens.append(tok)
            accs.append(acc)

        self.store.tick_cups(t=t_freeze - 3600)
        cup = self.store.q("SELECT * FROM cups WHERE status='entry'").fetchone()

        self.store.tick_cups(t=t_freeze + 1)
        cup_active = self.store.q("SELECT * FROM cups WHERE id=?", (cup["id"],)).fetchone()
        self.assertEqual(cup_active["status"], "round_1")
        self.assertEqual(cup_active["size"], 5)

        # Check entries
        entries = self.store.q("SELECT * FROM cup_entries WHERE cup_id=? ORDER BY seed ASC", (cup["id"],)).fetchall()
        self.assertEqual(len(entries), 5)
        # Highest rating is seed 1 (Player_4 with rating 1200)
        self.assertEqual(entries[0]["seed"], 1)
        self.assertEqual(entries[0]["account_id"], accs[4]["id"])

        # Check matches: bracket size 8 means 4 R1 matches, 3 are byes, 1 is played (seed 4 vs seed 5)
        r1_matches = self.store.q("SELECT * FROM cup_matches WHERE cup_id=? AND round=1 ORDER BY slot ASC", (cup["id"],)).fetchall()
        self.assertEqual(len(r1_matches), 4)

        byes = [m for m in r1_matches if m["b"] is None]
        self.assertEqual(len(byes), 3)
        played = [m for m in r1_matches if m["b"] is not None]
        self.assertEqual(len(played), 1)
        self.assertEqual(played[0]["status"], "open")
        self.assertEqual(played[0]["a_seed"], 4)
        self.assertEqual(played[0]["b_seed"], 5)

    # ---- 6. Scoring, Tie-Breakers & Refusal of Second Attack ----
    def test_tie_break_order_and_second_attack_refusal(self):
        """
        Verify:
        - Second attack refused (409)
        - Tie breakers: KOs > HP% > seconds > higher seed
        """
        t_freeze = self.T_FREEZE
        # Create 8 players for a clean 3-round tournament
        tokens = []
        accs = []
        for i in range(8):
            tok, acc = self._create_account(f"tb_p{i}", f"Player_{i}", days_old=10, fights=25, rating=1000.0 + (i * 20), t=t_freeze - 3600)
            tokens.append(tok)
            accs.append(acc)

        self.store.tick_cups(t=t_freeze - 3600)
        cup = self.store.q("SELECT * FROM cups WHERE status='entry'").fetchone()
        self.store.tick_cups(t=t_freeze + 1)

        # Pick match 1 in round 1
        m1 = self.store.q("SELECT * FROM cup_matches WHERE cup_id=? AND round=1 AND slot=1", (cup["id"],)).fetchone()
        p_a = m1["a"]
        p_b = m1["b"]
        tok_a = [t for t, a in zip(tokens, accs) if a["id"] == p_a][0]
        tok_b = [t for t, a in zip(tokens, accs) if a["id"] == p_b][0]

        # Player A attacks
        t_fight1 = t_freeze + 100
        with patch("server.now", return_value=t_fight1):
            st_a = self.store.fight_start_v2({"cup_match": m1["id"]}, auth=f"Bearer {tok_a}")
            self.assertEqual(st_a["cup_match"], m1["id"])

        # Second attack attempt by Player A -> 409
        with patch("server.now", return_value=t_fight1 + 5):
            with self.assertRaises(ApiError) as cm:
                self.store.fight_start_v2({"cup_match": m1["id"]}, auth=f"Bearer {tok_a}")
            self.assertEqual(cm.exception.status, 409)

        # Player A finishes fight: 2 KOs, 220 damage out of 370 HP, 45.0 seconds
        with patch("server.now", return_value=t_fight1 + 45.0):
            res_a = self.store.fight_end_v2(
                {"fight_id": st_a["fight_id"], "win": True, "damage": 220, "kos": 2, "rounds": 2},
                auth=f"Bearer {tok_a}",
            )
            self.assertIn("cup", res_a)
            self.assertEqual(res_a["cup"]["score"]["kos"], 2)

        # Test tie break in a direct decision function:
        match_dummy = {"id": 1, "a": "p_a", "b": "p_b", "a_seed": 1, "b_seed": 8}

        # Case 1: KOs difference
        atk1 = ("p_a", 3, 100.0, 45.0)
        atk2 = ("p_b", 2, 80.0, 30.0)
        self.assertEqual(self.store._decide_cup_match_winner(match_dummy, atk1, atk2), "p_a")

        # Case 2: HP% difference (same KOs)
        atk1 = ("p_a", 2, 75.5, 45.0)
        atk2 = ("p_b", 2, 80.2, 50.0)
        self.assertEqual(self.store._decide_cup_match_winner(match_dummy, atk1, atk2), "p_b")

        # Case 3: Duration difference (same KOs and HP%)
        atk1 = ("p_a", 2, 80.2, 35.0)
        atk2 = ("p_b", 2, 80.2, 45.0)
        self.assertEqual(self.store._decide_cup_match_winner(match_dummy, atk1, atk2), "p_a")

        # Case 4: Higher seed (seed 1 vs seed 8, same KOs, HP%, and time)
        atk1 = ("p_a", 2, 80.2, 35.0)
        atk2 = ("p_b", 2, 80.2, 35.0)
        self.assertEqual(self.store._decide_cup_match_winner(match_dummy, atk1, atk2), "p_a")

    # ---- 7. No-Show Rule ----
    def test_no_show_rule_resolution(self):
        """If a player doesn't attack, score is 0. If neither attacks, higher seed advances."""
        t_freeze = self.T_FREEZE
        tokens = []
        accs = []
        for i in range(4):
            tok, acc = self._create_account(f"ns_p{i}", f"Player_{i}", days_old=10, fights=25, rating=1000.0 + (i * 50), t=t_freeze - 3600)
            tokens.append(tok)
            accs.append(acc)

        self.store.tick_cups(t=t_freeze - 3600)
        cup = self.store.q("SELECT * FROM cups WHERE status='entry'").fetchone()
        self.store.tick_cups(t=t_freeze + 1)

        # Match 1: Player A attacks, Player B does not attack
        m1 = self.store.q("SELECT * FROM cup_matches WHERE cup_id=? AND round=1 AND slot=1", (cup["id"],)).fetchone()
        p_a = m1["a"]
        tok_a = [t for t, a in zip(tokens, accs) if a["id"] == p_a][0]

        with patch("server.now", return_value=t_freeze + 50):
            st = self.store.fight_start_v2({"cup_match": m1["id"]}, auth=f"Bearer {tok_a}")
        with patch("server.now", return_value=t_freeze + 75):
            self.store.fight_end_v2(
                {"fight_id": st["fight_id"], "win": False, "damage": 50, "kos": 0, "rounds": 1},
                auth=f"Bearer {tok_a}",
            )

        # Round 1 deadline passes (Saturday 06:00 Berlin / 05:00 UTC)
        # Advance clock to after Round 1 deadline
        dt_r1_end = datetime.datetime(2026, 11, 7, 5, 1, 0, tzinfo=datetime.timezone.utc)
        self.store.tick_cups(t=dt_r1_end.timestamp())

        # Match 1: Player A should be winner
        m1_res = self.store.q("SELECT * FROM cup_matches WHERE id=?", (m1["id"],)).fetchone()
        self.assertEqual(m1_res["winner"], p_a)
        self.assertEqual(m1_res["status"], "finished")

        # Match 2: Neither attacked -> Higher seed should advance
        m2 = self.store.q("SELECT * FROM cup_matches WHERE cup_id=? AND round=1 AND slot=2", (cup["id"],)).fetchone()
        higher_seed_id = m2["a"] if m2["a_seed"] < m2["b_seed"] else m2["b"]
        self.assertEqual(m2["winner"], higher_seed_id)
        self.assertEqual(m2["status"], "finished")

    # ---- 8. KOs Validation ----
    def test_kos_validation_in_fight_end(self):
        """Validation of kos field: bounds, damage sufficiency, win requires full KOs."""
        fighters = [
            {"productid": "f1", "hp": 100, "characterInfo": {"health": {"hp": 100}}},
            {"productid": "f2", "hp": 120, "characterInfo": {"health": {"hp": 120}}},
        ]
        t = self.T_FREEZE
        tok_a, acc_a = self._create_account("dev_ka", "Attacker", days_old=10, fights=25, t=t)
        tok_d, acc_d = self._create_account("dev_kd", "Defender", days_old=10, fights=25, team_fighters=fighters, t=t)

        with patch("server.now", return_value=t):
            st = self.store.fight_start_v2({"defender": acc_d["id"]}, auth=f"Bearer {tok_a}")
        fid = st["fight_id"]

        # 1. kos < 0 -> 400
        with patch("server.now", return_value=t + 25):
            with self.assertRaises(ApiError) as cm:
                self.store.fight_end_v2({"fight_id": fid, "win": False, "damage": 50, "rounds": 1, "kos": -1}, auth=f"Bearer {tok_a}")
            self.assertEqual(cm.exception.status, 400)

        # 2. kos > fighters count -> 400
        with patch("server.now", return_value=t + 25):
            with self.assertRaises(ApiError) as cm:
                self.store.fight_end_v2({"fight_id": fid, "win": False, "damage": 50, "rounds": 1, "kos": 3}, auth=f"Bearer {tok_a}")
            self.assertEqual(cm.exception.status, 400)

        # 3. kos = 2 requires 100 + 120 = 220 HP, but damage is only 150 -> 422 impossible kos
        with patch("server.now", return_value=t + 25):
            with self.assertRaises(ApiError) as cm:
                self.store.fight_end_v2({"fight_id": fid, "win": False, "damage": 150, "rounds": 2, "kos": 2}, auth=f"Bearer {tok_a}")
            self.assertEqual(cm.exception.status, 422)

        # 4. win=True but kos=1 (when 2 fighters exist) -> 422 win requires all defenders knocked out
        with patch("server.now", return_value=t + 25):
            with self.assertRaises(ApiError) as cm:
                self.store.fight_end_v2({"fight_id": fid, "win": True, "damage": 220, "rounds": 2, "kos": 1}, auth=f"Bearer {tok_a}")
            self.assertEqual(cm.exception.status, 422)

    # ---- 9. Full Tournament Lifecycle, Catch-up, and Rewards ----
    def test_full_tournament_lifecycle_and_rewards(self):
        """
        Run a 4-player cup from start to finish.
        Verify:
        - Advancement through rounds
        - Rewards: winner title in accounts.title, badge in badges table, entry results
        - Catchup after restart
        """
        t_freeze = self.T_FREEZE
        tokens = []
        accs = []
        for i in range(4):
            tok, acc = self._create_account(f"rew_p{i}", f"Player_{i}", days_old=10, fights=25, rating=1000.0 + (i * 100), t=t_freeze - 3600)
            tokens.append(tok)
            accs.append(acc)

        # Player 3 has rating 1300 (Seed 1)
        # Player 2 has rating 1200 (Seed 2)
        # Player 1 has rating 1100 (Seed 3)
        # Player 0 has rating 1000 (Seed 4)

        self.store.tick_cups(t=t_freeze - 3600)
        cup = self.store.q("SELECT * FROM cups WHERE status='entry'").fetchone()
        self.store.tick_cups(t=t_freeze + 1)

        cup = self.store.q("SELECT * FROM cups WHERE id=?", (cup["id"],)).fetchone()
        self.assertEqual(cup["status"], "round_1")

        # Round 1 matches:
        # Match 1: Seed 1 vs Seed 4 (Player 3 vs Player 0)
        # Match 2: Seed 2 vs Seed 3 (Player 2 vs Player 1)
        m1 = self.store.q("SELECT * FROM cup_matches WHERE cup_id=? AND round=1 AND slot=1", (cup["id"],)).fetchone()
        m2 = self.store.q("SELECT * FROM cup_matches WHERE cup_id=? AND round=1 AND slot=2", (cup["id"],)).fetchone()

        # Resolve Match 1: Player 3 attacks and Player 0 attacks
        tok_p3 = tokens[3]
        tok_p0 = tokens[0]
        with patch("server.now", return_value=t_freeze + 100):
            st = self.store.fight_start_v2({"cup_match": m1["id"]}, auth=f"Bearer {tok_p3}")
        with patch("server.now", return_value=t_freeze + 165):
            self.store.fight_end_v2(
                {"fight_id": st["fight_id"], "win": True, "damage": 370, "kos": 3, "rounds": 3},
                auth=f"Bearer {tok_p3}",
            )
        with patch("server.now", return_value=t_freeze + 170):
            st0 = self.store.fight_start_v2({"cup_match": m1["id"]}, auth=f"Bearer {tok_p0}")
        with patch("server.now", return_value=t_freeze + 195):
            self.store.fight_end_v2(
                {"fight_id": st0["fight_id"], "win": False, "damage": 50, "kos": 0, "rounds": 1},
                auth=f"Bearer {tok_p0}",
            )

        # Resolve Match 2: Player 2 attacks and Player 1 attacks
        tok_p2 = tokens[2]
        tok_p1 = tokens[1]
        with patch("server.now", return_value=t_freeze + 200):
            st = self.store.fight_start_v2({"cup_match": m2["id"]}, auth=f"Bearer {tok_p2}")
        with patch("server.now", return_value=t_freeze + 265):
            self.store.fight_end_v2(
                {"fight_id": st["fight_id"], "win": True, "damage": 370, "kos": 3, "rounds": 3},
                auth=f"Bearer {tok_p2}",
            )
        with patch("server.now", return_value=t_freeze + 270):
            st1 = self.store.fight_start_v2({"cup_match": m2["id"]}, auth=f"Bearer {tok_p1}")
        with patch("server.now", return_value=t_freeze + 295):
            self.store.fight_end_v2(
                {"fight_id": st1["fight_id"], "win": False, "damage": 50, "kos": 0, "rounds": 1},
                auth=f"Bearer {tok_p1}",
            )

        # Both R1 matches finished -> Round 2 automatically opened!
        cup = self.store.q("SELECT * FROM cups WHERE id=?", (cup["id"],)).fetchone()
        self.assertEqual(cup["status"], "round_2")

        # Final match: Player 3 vs Player 2
        m_final = self.store.q("SELECT * FROM cup_matches WHERE cup_id=? AND round=2 AND slot=1", (cup["id"],)).fetchone()
        self.assertEqual(m_final["status"], "open")
        self.assertEqual(m_final["a"], accs[3]["id"])
        self.assertEqual(m_final["b"], accs[2]["id"])

        # Final match: Player 3 scores 3 KOs in 65s, Player 2 scores 2 KOs in 45s
        with patch("server.now", return_value=t_freeze + 500):
            st3 = self.store.fight_start_v2({"cup_match": m_final["id"]}, auth=f"Bearer {tok_p3}")
        with patch("server.now", return_value=t_freeze + 565):
            self.store.fight_end_v2(
                {"fight_id": st3["fight_id"], "win": True, "damage": 370, "kos": 3, "rounds": 3},
                auth=f"Bearer {tok_p3}",
            )

        with patch("server.now", return_value=t_freeze + 600):
            st2 = self.store.fight_start_v2({"cup_match": m_final["id"]}, auth=f"Bearer {tok_p2}")
        with patch("server.now", return_value=t_freeze + 645):
            self.store.fight_end_v2(
                {"fight_id": st2["fight_id"], "win": False, "damage": 150, "kos": 1, "rounds": 2},
                auth=f"Bearer {tok_p2}",
            )

        # Tournament is now finished!
        cup_fin = self.store.q("SELECT * FROM cups WHERE id=?", (cup["id"],)).fetchone()
        self.assertEqual(cup_fin["status"], "finished")

        # Check winner rewards
        winner_acc = self.store.q("SELECT * FROM accounts WHERE id=?", (accs[3]["id"],)).fetchone()
        self.assertEqual(winner_acc["title"], "Dojo Cup Champion")

        # Check badges
        w_badge = self.store.q("SELECT * FROM badges WHERE account_id=? AND badge_id='cup_champion'", (accs[3]["id"],)).fetchone()
        self.assertIsNotNone(w_badge)
        self.assertEqual(w_badge["cup_id"], cup["id"])

        ru_badge = self.store.q("SELECT * FROM badges WHERE account_id=? AND badge_id='cup_runner_up'", (accs[2]["id"],)).fetchone()
        self.assertIsNotNone(ru_badge)
        self.assertEqual(ru_badge["cup_id"], cup["id"])

        # Check entry results
        res_w = self.store.q("SELECT result FROM cup_entries WHERE cup_id=? AND account_id=?", (cup["id"], accs[3]["id"])).fetchone()
        self.assertEqual(res_w["result"], "winner")
        res_ru = self.store.q("SELECT result FROM cup_entries WHERE cup_id=? AND account_id=?", (cup["id"], accs[2]["id"])).fetchone()
        self.assertEqual(res_ru["result"], "runner_up")

        # Check /v2/me returns title
        with patch("server.now", return_value=t_freeze + 700):
            me = self.store.me_v2(f"Bearer {tok_p3}")
            self.assertEqual(me["title"], "Dojo Cup Champion")

    def test_scheduler_restart_mid_round_catchup(self):
        """Simulate scheduler restarting after multiple round deadlines passed."""
        t_freeze = self.T_FREEZE
        tokens = []
        accs = []
        for i in range(4):
            tok, acc = self._create_account(f"cu_p{i}", f"Player_{i}", days_old=10, fights=25, t=t_freeze - 3600)
            tokens.append(tok)
            accs.append(acc)

        self.store.tick_cups(t=t_freeze - 3600)
        cup = self.store.q("SELECT * FROM cups WHERE status='entry'").fetchone()
        self.store.tick_cups(t=t_freeze + 1)

        # Server goes offline from Friday night until Monday morning (well after finals)
        dt_monday = datetime.datetime(2026, 11, 9, 8, 0, 0, tzinfo=datetime.timezone.utc)
        t_restart = dt_monday.timestamp()

        # On restart, single call to tick_cups catches up and concludes the tournament
        self.store.tick_cups(t=t_restart)

        cup_catchup = self.store.q("SELECT * FROM cups WHERE id=?", (cup["id"],)).fetchone()
        self.assertEqual(cup_catchup["status"], "finished")

    # ---- 10. Public HTML and API Endpoints ----
    def test_cup_endpoints_v2(self):
        """Test /v2/cup/current, /v2/cup/<id>, and /v2/cup/optout."""
        t_freeze = self.T_FREEZE
        tok, acc = self._create_account("ep_p1", "Player1", days_old=10, fights=25, t=t_freeze - 3600)
        self.store.tick_cups(t=t_freeze - 3600)

        # /v2/cup/current
        with patch("server.now", return_value=t_freeze - 3600):
            cur = self.store.cup_current_v2(auth=f"Bearer {tok}")
            self.assertIsNotNone(cur["cup"])
            self.assertEqual(cur["cup"]["status"], "entry")
            self.assertFalse(cur["opted_out"])

            # /v2/cup/<id>
            cid = cur["cup"]["id"]
            detail = self.store.cup_detail_v2(str(cid))
            self.assertEqual(detail["cup"]["id"], cid)
            self.assertIn("matches", detail)
            self.assertIn("entries", detail)

    def test_cup_public_html_rendering(self):
        """Test public HTML /cup and /cup/<id>."""
        t_freeze = self.T_FREEZE
        _, acc = self._create_account("html_p1", "<b>XSSPlayer</b>", days_old=10, fights=25, t=t_freeze - 3600)
        self.store.tick_cups(t=t_freeze - 3600)

        html_all = self.store.render_cup_html()
        self.assertIn("<!DOCTYPE html>", html_all)
        self.assertIn("Weekly Dojo Cup", html_all)

        cup = self.store.q("SELECT id FROM cups LIMIT 1").fetchone()
        html_one = self.store.render_cup_html(cup_id=cup["id"])
        self.assertIn("<!DOCTYPE html>", html_one)
        # Ensure escaped name
        self.assertNotIn("<b>XSSPlayer</b>", html_one)

    # ---- 11. Admin Endpoints & Audit Logging ----
    def test_admin_cup_actions_and_logs(self):
        """Test admin overview, create, cancel, advance, and verify admin_log."""
        # Overview
        ov = self.store.admin_cups_overview()
        self.assertIn("cups", ov)
        self.assertIn("templates", ov)

        # Create cup
        res_create = self.store.admin_cup_create({"template_id": 1}, admin="test_admin")
        self.assertIn("cup_id", res_create)
        new_cid = res_create["cup_id"]

        # Cancel cup
        self.store.admin_cup_cancel({"cup_id": new_cid, "reason": "test cancel"}, admin="test_admin")
        cup_c = self.store.q("SELECT status FROM cups WHERE id=?", (new_cid,)).fetchone()
        self.assertEqual(cup_c["status"], "cancelled")

        # Verify admin_log has entries
        logs = self.store.q("SELECT * FROM admin_log WHERE admin='test_admin' ORDER BY id ASC").fetchall()
        actions = [log["action"] for log in logs]
        self.assertIn("cup_create", actions)
        self.assertIn("cup_cancel", actions)


if __name__ == "__main__":
    unittest.main()
