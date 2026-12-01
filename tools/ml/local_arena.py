#!/usr/bin/env python3
"""The arena games people's computers play for the nightly run (the app's "Test new bots").

usage: local_arena.py candidates <pending dir> <out.json> [--run ID] [--iterations N] [--turns N]
       local_arena.py collect <dir with local-arena-*.jsonl(.gz)> <candidate dir> <arena dir>

candidates: the parts the arena couldn't decide on yet (pending/state.json and each part's model,
the files the next run tests again), as one file the app reads: {"run", "iterations", "turns",
"parts": [{"part", "hash", "model": the model file's text}]}. The hash is the model file's
(sha256, 16 hex digits): the next run's candidate/<part>.json is the same file.

collect: the pairs the computers played ({"part","hash","pair","at"} lines, engine learn.h
arena_candidates), those whose hash is the one tested tonight (candidate/<part>.json): written as
one arena result per part (arena-<part>-9000.json, the format of ygoe-cli arena --out), so
arena.py counts them with the runners' pairs. Pairs of a model no longer tested are left out.
"""
import glob
import gzip
import hashlib
import json
import os
import sys


def file_hash(path):
    with open(path, "rb") as fh:
        return hashlib.sha256(fh.read()).hexdigest()[:16]


def candidates(pending, out, run="", iterations=200, turns=12):
    state_path = os.path.join(pending, "state.json")
    state = json.load(open(state_path)) if os.path.exists(state_path) else {}
    parts = []
    for part in sorted(state):
        path = os.path.join(pending, f"{part}.json")
        if not os.path.exists(path):
            continue
        parts.append({"part": part, "hash": file_hash(path), "model": open(path, encoding="utf-8").read(),
                      "pairs": len(state[part].get("pairs", [])), "runs": state[part].get("runs", 0)})
    json.dump({"run": run, "iterations": iterations, "turns": turns, "parts": parts}, open(out, "w"), separators=(",", ":"))
    print(f"{len(parts)} candidates for the computers: {', '.join(p['part'] for p in parts) or 'none'}")
    return len(parts)


def read_lines(path):
    opener = gzip.open if path.endswith(".gz") else open
    try:
        with opener(path, "rt", encoding="utf-8") as fh:
            for line in fh:
                line = line.strip()
                if line:
                    yield line
    except (OSError, EOFError):
        return


def collect(src, candidate, arena):
    want = {}
    for path in glob.glob(os.path.join(candidate, "*.json")):
        want[os.path.basename(path)[:-5]] = file_hash(path)
    pairs, stale = {}, 0
    for path in sorted(glob.glob(os.path.join(src, "local-arena-*"))):
        for line in read_lines(path):
            try:
                d = json.loads(line)
                part, h, p = d["part"], d["hash"], float(d["pair"])
            except (ValueError, KeyError, TypeError):
                continue
            if want.get(part) != h or not 0 <= p <= 1:
                stale += 1
                continue
            pairs.setdefault(part, []).append(p)
    os.makedirs(arena, exist_ok=True)
    for part, ps in sorted(pairs.items()):
        json.dump({"score": sum(ps) / len(ps), "games": 2 * len(ps), "pairs": ps, "source": "computers"},
                  open(os.path.join(arena, f"arena-{part}-9000.json"), "w"))
        print(f"{part}: {len(ps)} pairs from the computers (average {sum(ps) / len(ps):.3f})")
    if stale:
        print(f"{stale} pairs of models no longer tested, left out")
    return pairs


if __name__ == "__main__":
    a = sys.argv[1:]
    if len(a) >= 3 and a[0] == "candidates":
        opts = dict(zip(a[3::2], a[4::2]))
        candidates(a[1], a[2], opts.get("--run", ""), int(opts.get("--iterations", 200)), int(opts.get("--turns", 12)))
    elif len(a) == 4 and a[0] == "collect":
        collect(a[1], a[2], a[3])
    else:
        sys.exit(__doc__)
