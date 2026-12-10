#!/usr/bin/env python3
"""Decides the arena (ygoe-cli arena results in a folder): which new parts to keep.

usage: arena.py <dir with arena-<part>-<seed>.json> [--pending pending.json] [--out-pending state.json]
                [--run RUN_ID]          (prints the decision as JSON)

Each new part (value_net, policy, nonengine_timing) was tested alone: the current bots with
only that part replaced, against the current bots. Each deal was played twice, the bots swapping
seats, so a pair's score (0..1) has most of the luck of the draw cancelled.

One run's arena (about 60 pairs a part) only tells a part worth 5-8% from luck; a night of
learning is usually worth less. So a part that is neither clearly better nor clearly worse stays
a candidate: the next runs test the same part again (not a new one) and its pairs add up
(--pending: the pairs of the earlier runs, written by --out-pending), for up to MAX_RUNS runs.

  keep:    at least 20 pairs, average >= 0.51 and more than 1.5 standard errors above 0.5
           (stricter than one look needs, since a candidate is looked at several times)
  reject:  average more than 1.5 standard errors below 0.5; or, from its 2nd run, more than 1
           standard error below (clearly behind: the arena's time goes to the others); or
           MAX_RUNS runs without a keep while behind or even, LONG_RUNS while ahead
  pending: otherwise (tested again next run; its pairs carry on when another part is kept)

The opening book (part "book", --book-state) is measured the same way but never kept: the same bots
with and without their books (ygoe-cli arena --books --vs-no-books). Its pairs add up in their own
state file until it is decided ("helps" or "no gain"), then the measuring starts again.

A part ahead after MAX_RUNS runs gets up to LONG_RUNS (7 Dec: the half-strength value network was
rejected at 0.524 after 160 pairs; a gain that small needs about 300 pairs to show).
"""
import argparse
import glob
import json
import math
import os
import re

MAX_RUNS = 4
LONG_RUNS = 8


def stats(pairs):
    n = len(pairs)
    mean = sum(pairs) / n if n else 0.5
    sd = math.sqrt(sum((p - mean) ** 2 for p in pairs) / (n - 1)) if n > 1 else 0.5
    se = sd / math.sqrt(n) if n else 0.5
    return n, mean, se


def decide(results, earlier=None):
    earlier = earlier or {}
    tonight, games, points = [], 0, 0.0
    for r in results:
        tonight += r.get("pairs", [])
        games += r["games"]
        points += r["score"] * r["games"]
    pairs = list(earlier.get("pairs", [])) + tonight
    runs = int(earlier.get("runs", 0)) + 1
    n, mean, se = stats(pairs)
    if n >= 20 and mean >= 0.51 and mean - 1.5 * se > 0.5:
        decision = "keep"
    elif (n >= 20 and mean + 1.5 * se < 0.5) or (runs >= 2 and n >= 20 and mean + se < 0.5) \
            or (runs >= MAX_RUNS and mean <= 0.5) or runs >= LONG_RUNS:
        decision = "reject"
    else:
        decision = "pending"
    return {"score": points / games if games else 0.5, "games": games, "pairs_tonight": len(tonight),
            "pairs": n, "pair_mean": mean, "standard_error": se, "runs": runs,
            "since": earlier.get("since"), "decision": decision, "keep": decision == "keep",
            "_pairs": pairs}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--pending")
    ap.add_argument("--out-pending")
    ap.add_argument("--run", default="")
    ap.add_argument("--book-state", help="the book test's pairs so far (read and rewritten)")
    a = ap.parse_args()
    pending = {}
    if a.pending and os.path.exists(a.pending):
        try:
            pending = json.load(open(a.pending))
        except ValueError:
            pending = {}
    by_part = {}
    for f in sorted(glob.glob(os.path.join(a.dir, "arena-*.json"))):
        m = re.match(r"arena-(?:(.+)-)?\d+\.json$", os.path.basename(f))
        part = (m.group(1) if m and m.group(1) else "all")
        try:
            by_part.setdefault(part, []).append(json.load(open(f)))
        except (OSError, ValueError):
            continue
    book = by_part.pop("book", None)
    parts = {p: decide(rs, pending.get(p)) for p, rs in sorted(by_part.items())}
    kept = any(d["keep"] for d in parts.values())
    if book is not None:
        earlier = {}
        if a.book_state and os.path.exists(a.book_state):
            try:
                earlier = json.load(open(a.book_state))
            except ValueError:
                earlier = {}
        d = decide(book, earlier)
        d["decision"] = {"keep": "helps", "reject": "no gain"}.get(d["decision"], d["decision"])
        d["keep"] = False
        if a.book_state:
            json.dump({"pairs": d["_pairs"], "runs": d["runs"], "since": d["since"] or a.run}
                      if d["decision"] == "pending" else {}, open(a.book_state, "w"))
        parts["book"] = d
    state = {}
    for p, d in parts.items():
        # (the book has no candidate to keep: its pairs are in --book-state; listed here, the keep
        # job copied candidate/book.json, which doesn't exist, and failed: 10 Dec)
        if d["decision"] != "pending" or p == "book":
            continue
        # (a part kept changes the bots the others are measured against a little, much less than
        # one run's noise: their pairs carry on; restarting them every time the value network
        # won kept the move policy at 60 pairs until its runs ran out)
        state[p] = {"pairs": d["_pairs"], "runs": d["runs"], "since": d["since"] or a.run}
    for p, st in pending.items():
        if p not in parts:  # its arena didn't run (a failed job): as it was
            state[p] = st
    for d in parts.values():
        d.pop("_pairs", None)
    if a.out_pending:
        json.dump(state, open(a.out_pending, "w"))
    print(json.dumps({"parts": parts, "keep": kept, "pending": sorted(state)}))


if __name__ == "__main__":
    main()
