"""Unit tests for the pure tournament bracket engine (bracket.py)."""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(__file__))

from bracket import (
    advance_match_winner,
    generate_bracket,
    get_round1_seed_order,
    next_power_of_two,
    seed_entries,
)


class TestBracketEngine(unittest.TestCase):
    def test_next_power_of_two(self):
        self.assertEqual(next_power_of_two(2), 4)
        self.assertEqual(next_power_of_two(4), 4)
        self.assertEqual(next_power_of_two(5), 8)
        self.assertEqual(next_power_of_two(8), 8)
        self.assertEqual(next_power_of_two(13), 16)
        self.assertEqual(next_power_of_two(16), 16)
        self.assertEqual(next_power_of_two(33), 64)
        self.assertEqual(next_power_of_two(64), 64)

    def test_seed_entries_and_tie_breaks(self):
        # Different ratings
        entries = [
            {"account_id": "acc_b", "rating": 1100.0},
            {"account_id": "acc_a", "rating": 1200.0},
            {"account_id": "acc_c", "rating": 1000.0},
        ]
        seeded = seed_entries(entries, "cup_test")
        self.assertEqual([e["account_id"] for e in seeded], ["acc_a", "acc_b", "acc_c"])
        self.assertEqual([e["seed"] for e in seeded], [1, 2, 3])

        # Tied ratings broken by random draw seeded by cup_id
        tied_entries = [
            {"account_id": f"p{i}", "rating": 1000.0} for i in range(10)
        ]
        seeded_1 = seed_entries(tied_entries, "cup_alpha")
        # Run again with different input order to ensure determinism
        import random
        shuffled = list(tied_entries)
        random.seed(42)
        random.shuffle(shuffled)
        seeded_2 = seed_entries(shuffled, "cup_alpha")
        self.assertEqual(
            [e["account_id"] for e in seeded_1],
            [e["account_id"] for e in seeded_2],
            "Seeding must be deterministic for the same cup_id regardless of input order",
        )

        # Different cup_id should produce a different tie-break order with high probability
        seeded_3 = seed_entries(tied_entries, "cup_beta_different_id_9999")
        self.assertNotEqual(
            [e["account_id"] for e in seeded_1],
            [e["account_id"] for e in seeded_3],
            "Different cup_id should seed tie break differently",
        )

    def test_round1_seed_order(self):
        # 4 entrants
        order_4 = get_round1_seed_order(4)
        self.assertEqual(order_4, [(1, 4), (2, 3)])

        # 8 entrants
        order_8 = get_round1_seed_order(8)
        self.assertEqual(order_8, [(1, 8), (4, 5), (3, 6), (2, 7)])

        # 16 entrants: standard seed order 1v16, 8v9, 5v12, 4v13...
        order_16 = get_round1_seed_order(16)
        self.assertEqual(
            order_16,
            [(1, 16), (8, 9), (5, 12), (4, 13), (3, 14), (6, 11), (7, 10), (2, 15)],
        )

    def test_top_seeds_meet_only_in_final(self):
        for size in [4, 8, 16, 32, 64]:
            entries = [{"account_id": f"p_{i}", "rating": 2000 - i} for i in range(1, size + 1)]
            bracket = generate_bracket(f"cup_{size}", entries)
            matches_by_id = {m["id"]: m for m in bracket["matches"]}

            # Advance all matches assuming the higher seed always wins
            for r in range(1, bracket["total_rounds"]):
                r_matches = [m for m in bracket["matches"] if m["round"] == r]
                for m in r_matches:
                    if m["winner"] is None:
                        # Winner is the higher seed between a and b
                        higher = m["a"] if m["a_seed"] < m["b_seed"] else m["b"]
                        advance_match_winner(bracket["matches"], m["id"], higher)

            # Check final match
            final_matches = [m for m in bracket["matches"] if m["round"] == bracket["total_rounds"]]
            self.assertEqual(len(final_matches), 1)
            final = final_matches[0]
            self.assertIn(final["a_seed"], (1, 2))
            self.assertIn(final["b_seed"], (1, 2))
            self.assertNotEqual(final["a_seed"], final["b_seed"])

    def test_4_entrants(self):
        entries = [{"account_id": f"p{i}", "rating": 1000 + i * 50} for i in range(1, 5)]
        b = generate_bracket("cup_4", entries)
        self.assertEqual(b["bracket_size"], 4)
        self.assertEqual(b["total_rounds"], 2)
        # Total matches: 2 in R1, 1 in R2 = 3 matches
        self.assertEqual(len(b["matches"]), 3)
        # No byes
        r1_matches = [m for m in b["matches"] if m["round"] == 1]
        for m in r1_matches:
            self.assertIsNotNone(m["a"])
            self.assertIsNotNone(m["b"])
            self.assertEqual(m["status"], "open")
            self.assertIsNone(m["winner"])

    def test_5_entrants_with_byes(self):
        # 5 entrants in size 8: seeds 1..5 exist, 6..8 are byes
        # Seeds 1, 2, 3 get byes!
        entries = [{"account_id": f"p{i}", "rating": 1000 + i * 50} for i in range(1, 6)]
        b = generate_bracket("cup_5", entries)
        self.assertEqual(b["bracket_size"], 8)
        self.assertEqual(b["total_rounds"], 3)
        # Total matches: 4 in R1, 2 in R2, 1 in R3 = 7 matches
        self.assertEqual(len(b["matches"]), 7)

        # In R1: 3 matches have byes (created already won), 1 match is open (seed 4 vs seed 5)
        r1_matches = [m for m in b["matches"] if m["round"] == 1]
        bye_matches = [m for m in r1_matches if m["status"] == "finished"]
        open_matches = [m for m in r1_matches if m["status"] == "open"]
        self.assertEqual(len(bye_matches), 3)
        self.assertEqual(len(open_matches), 1)

        # Seed 4 vs Seed 5 is the open match
        open_m = open_matches[0]
        self.assertEqual(set([open_m["a_seed"], open_m["b_seed"]]), {4, 5})

        # Check that bye winners are already placed into Round 2
        r2_matches = [m for m in b["matches"] if m["round"] == 2]
        # Match 1 in R2 has seed 1 in 'a', waiting for winner of 4v5 in 'b'
        self.assertEqual(r2_matches[0]["a_seed"], 1)
        self.assertIsNone(r2_matches[0]["b"])
        # Match 2 in R2 has seed 3 in 'a' and seed 2 in 'b' (both bye winners!)
        self.assertEqual(r2_matches[1]["a_seed"], 3)
        self.assertEqual(r2_matches[1]["b_seed"], 2)

    def test_8_entrants(self):
        entries = [{"account_id": f"p{i}", "rating": 1000 + i * 10} for i in range(1, 9)]
        b = generate_bracket("cup_8", entries)
        self.assertEqual(b["bracket_size"], 8)
        self.assertEqual(b["total_rounds"], 3)
        self.assertEqual(len(b["matches"]), 7)
        r1_matches = [m for m in b["matches"] if m["round"] == 1]
        for m in r1_matches:
            self.assertEqual(m["status"], "open")
            self.assertIsNotNone(m["a"])
            self.assertIsNotNone(m["b"])

    def test_13_entrants_with_byes(self):
        # 13 entrants in size 16: seeds 1..13 exist, 14, 15, 16 are byes
        # Seeds 1, 2, 3 get byes
        entries = [{"account_id": f"p{i}", "rating": 1000 + i * 10} for i in range(1, 14)]
        b = generate_bracket("cup_13", entries)
        self.assertEqual(b["bracket_size"], 16)
        self.assertEqual(b["total_rounds"], 4)
        # Matches: 8 + 4 + 2 + 1 = 15
        self.assertEqual(len(b["matches"]), 15)

        r1_matches = [m for m in b["matches"] if m["round"] == 1]
        bye_matches = [m for m in r1_matches if m["status"] == "finished"]
        open_matches = [m for m in r1_matches if m["status"] == "open"]
        self.assertEqual(len(bye_matches), 3)
        self.assertEqual(len(open_matches), 5)

        # Seeds 1, 2, 3 are the winners of the bye matches
        bye_winner_seeds = {m["a_seed"] for m in bye_matches}
        self.assertEqual(bye_winner_seeds, {1, 2, 3})

    def test_64_entrants(self):
        entries = [{"account_id": f"p{i}", "rating": 1000 + i} for i in range(1, 65)]
        b = generate_bracket("cup_64", entries)
        self.assertEqual(b["bracket_size"], 64)
        self.assertEqual(b["total_rounds"], 6)
        # Matches: 32 + 16 + 8 + 4 + 2 + 1 = 63 matches
        self.assertEqual(len(b["matches"]), 63)
        # All round 1 matches are open
        r1_matches = [m for m in b["matches"] if m["round"] == 1]
        self.assertEqual(len(r1_matches), 32)
        for m in r1_matches:
            self.assertEqual(m["status"], "open")
            self.assertIsNotNone(m["a"])
            self.assertIsNotNone(m["b"])

    def test_advance_match_winner(self):
        entries = [{"account_id": f"p{i}", "rating": 1000 + i * 10} for i in range(1, 5)]
        b = generate_bracket("cup_test_adv", entries)
        matches = b["matches"]
        r1_m1 = [m for m in matches if m["round"] == 1 and m["slot"] == 1][0]
        r1_m2 = [m for m in matches if m["round"] == 1 and m["slot"] == 2][0]
        final = [m for m in matches if m["round"] == 2][0]

        self.assertIsNone(final["a"])
        self.assertIsNone(final["b"])
        self.assertEqual(final["status"], "pending")

        # Winner of match 1 advances to final side 'a'
        adv1 = advance_match_winner(matches, r1_m1["id"], r1_m1["a"])
        self.assertEqual(adv1["id"], final["id"])
        self.assertEqual(final["a"], r1_m1["a"])
        self.assertIsNone(final["b"])
        self.assertEqual(final["status"], "pending")

        # Winner of match 2 advances to final side 'b' -> both sides known, opens!
        adv2 = advance_match_winner(matches, r1_m2["id"], r1_m2["b"])
        self.assertEqual(adv2["id"], final["id"])
        self.assertEqual(final["b"], r1_m2["b"])
        self.assertEqual(final["status"], "open")

        # Winner of final match returns None (no next_match)
        adv3 = advance_match_winner(matches, final["id"], final["a"])
        self.assertIsNone(adv3)
        self.assertEqual(final["winner"], final["a"])
        self.assertEqual(final["status"], "finished")


if __name__ == "__main__":
    unittest.main()
