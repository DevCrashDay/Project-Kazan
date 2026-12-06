"""Pure Python tournament bracket engine for Tekken Dojo Cup.

Standard library only. No database access.
Handles seeding, tie breaks, power-of-two padding, standard seed placement,
byes created already won, and link tracking (next_match / next_side).
"""
import math
import random
from typing import Any, Dict, List, Optional, Tuple


def seed_entries(entries: List[Dict[str, Any]], cup_id: Any) -> List[Dict[str, Any]]:
    """Seed entrants by rating descending.
    
    Ties are broken deterministically by a random draw seeded with the cup_id.
    Returns a new list of dicts with an added 'seed' key (1, 2, ...).
    """
    if not entries:
        return []

    # Sort deterministically by account_id first so random draw is consistent
    # regardless of input order.
    sorted_by_id = sorted(entries, key=lambda e: str(e.get("account_id", "")))
    rng = random.Random(str(cup_id))
    tiebreakers = {str(e.get("account_id", "")): rng.random() for e in sorted_by_id}

    # Sort primarily by rating descending, secondarily by tiebreaker descending
    sorted_entries = sorted(
        entries,
        key=lambda e: (
            -float(e.get("rating", 0.0)),
            -tiebreakers[str(e.get("account_id", ""))],
        ),
    )

    result = []
    for idx, e in enumerate(sorted_entries, 1):
        item = dict(e)
        item["seed"] = idx
        result.append(item)
    return result


def next_power_of_two(n: int) -> int:
    """Return the next power of two >= n, minimum 4."""
    if n <= 4:
        return 4
    return 2 ** math.ceil(math.log2(n))


def get_round1_seed_order(bracket_size: int) -> List[Tuple[int, int]]:
    """Generate standard tournament seed pairings for round 1.
    
    For bracket_size = 16:
    [(1, 16), (8, 9), (5, 12), (4, 13), (3, 14), (6, 11), (7, 10), (2, 15)]
    Ensures seed 1 and seed 2 can only meet in the final.
    """
    if bracket_size < 2 or (bracket_size & (bracket_size - 1)) != 0:
        raise ValueError(f"bracket_size must be a power of two >= 2, got {bracket_size}")

    matches = [(1, 2)]
    cur = 2
    while cur < bracket_size:
        cur *= 2
        next_matches = []
        for a, b in matches:
            next_matches.append((a, cur + 1 - a))
            next_matches.append((cur + 1 - b, b))
        matches = next_matches

    # Normalize each pair so the higher seed (smaller integer) is first
    normalized = []
    for a, b in matches:
        if a < b:
            normalized.append((a, b))
        else:
            normalized.append((b, a))
    return normalized


def generate_bracket(
    cup_id: Any,
    entries: List[Dict[str, Any]],
) -> Dict[str, Any]:
    """Generate the full single-elimination tournament bracket.
    
    Empty spots in round 1 are byes for the top seeds, created already won.
    Each match records next_match and next_side.
    Returns:
      {
        "bracket_size": int,
        "total_rounds": int,
        "seeded_entries": [...],
        "matches": [...]
      }
    """
    if len(entries) < 2:
        raise ValueError("At least 2 entrants required to generate a bracket")

    seeded = seed_entries(entries, cup_id)
    k = len(seeded)
    bracket_size = next_power_of_two(k)
    total_rounds = int(math.log2(bracket_size))

    seed_to_entry = {e["seed"]: e for e in seeded}
    matches: List[Dict[str, Any]] = []
    matches_by_id: Dict[str, Dict[str, Any]] = {}

    # Initialize all match shells for all rounds
    for r in range(1, total_rounds + 1):
        num_matches = bracket_size // (2 ** r)
        for s in range(1, num_matches + 1):
            match_id = f"{cup_id}_r{r}_m{s}"
            if r < total_rounds:
                next_match_id = f"{cup_id}_r{r + 1}_m{((s - 1) // 2) + 1}"
                next_side = "a" if ((s - 1) % 2 == 0) else "b"
            else:
                next_match_id = None
                next_side = None

            m = {
                "id": match_id,
                "cup_id": str(cup_id),
                "round": r,
                "slot": s,
                "a": None,
                "b": None,
                "winner": None,
                "status": "pending",
                "next_match": next_match_id,
                "next_side": next_side,
                "a_seed": None,
                "b_seed": None,
            }
            matches.append(m)
            matches_by_id[match_id] = m

    # Place Round 1 seeds
    r1_seed_pairs = get_round1_seed_order(bracket_size)
    for s, (sa, sb) in enumerate(r1_seed_pairs, 1):
        match_id = f"{cup_id}_r1_m{s}"
        m = matches_by_id[match_id]
        entrant_a = seed_to_entry.get(sa)
        entrant_b = seed_to_entry.get(sb)

        m["a"] = entrant_a.get("account_id") if entrant_a else None
        m["b"] = entrant_b.get("account_id") if entrant_b else None
        m["a_seed"] = sa
        m["b_seed"] = sb

        # If opponent is a BYE (empty slot):
        if entrant_b is None and entrant_a is not None:
            m["winner"] = m["a"]
            m["status"] = "finished"
        elif entrant_a is None and entrant_b is not None:
            m["winner"] = m["b"]
            m["status"] = "finished"
        elif entrant_a is not None and entrant_b is not None:
            m["status"] = "open" if m["round"] == 1 else "pending"

    # Forward any already decided winners (e.g. byes) to subsequent rounds
    for m in matches:
        if m["winner"] is not None and m["next_match"]:
            target = matches_by_id.get(m["next_match"])
            if target:
                if m["next_side"] == "a":
                    target["a"] = m["winner"]
                    target["a_seed"] = m["a_seed"] if m["winner"] == m["a"] else m["b_seed"]
                elif m["next_side"] == "b":
                    target["b"] = m["winner"]
                    target["b_seed"] = m["a_seed"] if m["winner"] == m["a"] else m["b_seed"]

    return {
        "bracket_size": bracket_size,
        "total_rounds": total_rounds,
        "seeded_entries": seeded,
        "matches": matches,
    }


def advance_match_winner(
    matches: List[Dict[str, Any]],
    match_id: str,
    winner_id: str,
) -> Optional[Dict[str, Any]]:
    """Update a match with its winner and advance the winner to the next round.
    
    Returns the target match if advanced, or None if it was the final match.
    """
    matches_by_id = {m["id"]: m for m in matches}
    m = matches_by_id.get(match_id)
    if not m:
        raise ValueError(f"Match not found: {match_id}")

    m["winner"] = winner_id
    m["status"] = "finished"

    if m["next_match"]:
        target = matches_by_id.get(m["next_match"])
        if target:
            winner_seed = m["a_seed"] if winner_id == m["a"] else m["b_seed"]
            if m["next_side"] == "a":
                target["a"] = winner_id
                target["a_seed"] = winner_seed
            elif m["next_side"] == "b":
                target["b"] = winner_id
                target["b_seed"] = winner_seed

            # If both sides are now filled and status was pending, it can open
            if target["a"] is not None and target["b"] is not None and target["status"] == "pending":
                target["status"] = "open"
            return target
    return None
