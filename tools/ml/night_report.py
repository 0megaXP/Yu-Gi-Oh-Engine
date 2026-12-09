#!/usr/bin/env python3
"""What each nightly run did with what people's computers sent (the app shows it in its training
screen): night-reports.json in the ml-data release, the latest runs first.

usage: night_report.py used <out.json> <dir> [...]
       night_report.py report --used used.json --arena arena.json --arena-dir arena --arena-files ids.txt
                              --run ID --started ISO-TIME --changed TEXT --reports night-reports.json --out night-reports.json

used (train job): the computers' uploads in the folders the run learned from (local-pos-*,
local-pol-*, local-sims-*, local-ne-*, local-games-*: games, policy examples, simulator duels,
non-engine cards): their names, how much they held, and since when (`since`, ms: the oldest upload
still read; 0 when an archive of older ones is read too). An app counts its own uploads made
between `since` and the run's start (`started`): names alone don't last, the archives pack them
after a day.

report (keep job): one entry for the run, added to the earlier ones (the latest 40): the uploads
used, the test games the computers played for each undecided part (local-arena-*), each part's
decision, and what was kept.
"""
import argparse
import gzip
import json
import os
import sys
import time

KEEP = 40


def lines_of(path):
    opener = gzip.open if path.endswith(".gz") else open
    try:
        with opener(path, "rt", encoding="utf-8") as fh:
            for line in fh:
                if line.strip():
                    yield line
    except (OSError, EOFError):
        return


def used(out, dirs):
    files, games = [], set()
    positions = examples = starts = moves = 0
    since, archived = 10 ** 15, False
    for d in dirs:
        if not os.path.isdir(d):
            continue
        for name in sorted(os.listdir(d)):
            # (the folders hold each upload twice, gzipped and unpacked: the .gz counts)
            if not name.startswith("local-") or not name.endswith(".gz"):
                continue
            kind = name.split("-")[1]
            if kind not in ("pos", "pol", "sims", "ne", "games"):
                continue
            if "-0-archive" not in name:
                files.append(name)
                try:
                    since = min(since, int(name.split("-")[2]))
                except (IndexError, ValueError):
                    pass
            else:
                archived = True
            for line in lines_of(os.path.join(d, name)):
                if kind == "pos":
                    positions += 1
                    try:
                        games.add(json.loads(line).get("game", ""))
                    except ValueError:
                        pass
                elif kind == "pol":
                    examples += 1
                elif '"kind":"start"' in line:
                    starts += 1
                elif '"kind":"hex"' in line:
                    moves += 1
    games.discard("")
    rep = {"files": files, "games": len(games), "positions": positions, "policy_examples": examples,
           "sim_starts": starts, "sim_moves": moves, "since": 0 if archived or not files else since}
    json.dump(rep, open(out, "w"))
    print(json.dumps({k: v for k, v in rep.items() if k != "files"}), f"({len(files)} uploads by name)")


def report(a):
    def load(path, default):
        try:
            return json.load(open(path))
        except (OSError, ValueError, TypeError):
            return default
    u = load(a.used, {})
    arena = load(a.arena, {}).get("parts", {})
    names = []
    if a.arena_files and os.path.exists(a.arena_files):
        names = [l.split()[1] for l in open(a.arena_files) if len(l.split()) >= 2]
    parts = {}
    for part, d in arena.items():
        local = load(os.path.join(a.arena_dir, f"arena-{part}-9000.json"), {}) if a.arena_dir else {}
        parts[part] = {"decision": d.get("decision"), "pairs": d.get("pairs", 0), "pair_mean": round(d.get("pair_mean", 0.5), 4),
                       "pairs_tonight": d.get("pairs_tonight", 0), "computer_pairs": len(local.get("pairs", []))}
    started = 0
    if a.started:
        try:
            import datetime
            started = int(datetime.datetime.fromisoformat(a.started.replace("Z", "+00:00")).timestamp())
        except ValueError:
            started = 0
    entry = {"run": a.run, "at": int(time.time()), "started": started or int(time.time()), "since": u.get("since", 0),
             "files": u.get("files", []) + names,
             "games": u.get("games", 0), "positions": u.get("positions", 0), "policy_examples": u.get("policy_examples", 0),
             "sim_starts": u.get("sim_starts", 0), "sim_moves": u.get("sim_moves", 0), "parts": parts, "changed": a.changed}
    earlier = load(a.reports, {}).get("runs", []) if a.reports else []
    runs = [entry] + [r for r in earlier if r.get("run") != a.run]
    json.dump({"runs": runs[:KEEP]}, open(a.out, "w"), separators=(",", ":"))
    print(json.dumps({k: v for k, v in entry.items() if k != "files"}))


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "used":
        used(sys.argv[2], sys.argv[3:])
        return
    if len(sys.argv) >= 2 and sys.argv[1] == "report":
        ap = argparse.ArgumentParser()
        for k in ("--used", "--arena", "--arena-dir", "--arena-files", "--run", "--started", "--changed", "--reports", "--out"):
            ap.add_argument(k, default="")
        report(ap.parse_args(sys.argv[2:]))
        return
    sys.exit(__doc__)


if __name__ == "__main__":
    main()
