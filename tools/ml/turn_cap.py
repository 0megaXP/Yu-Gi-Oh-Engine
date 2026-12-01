#!/usr/bin/env python3
"""Self-play games cut at the turn limit: neither bot won in time (both decks bricked, or a bot
that keeps passing). Cut games are scored by the evaluator's win chance, not a result, so a deck
cut often has a win rate that says little.

usage: turn_cap.py <games.jsonl[.gz]> [...] [--cards data/cards.tsv]

Prints the share of games cut, and the archetypes cut most often (share of their own games).
"""
import collections
import gzip
import json
import sys


def archetype_names(path):
    # an archetype's name: the most common first word of its cards' names (Toon, Angelechy...)
    words = collections.defaultdict(collections.Counter)
    try:
        with open(path, encoding="utf-8") as fh:
            for line in fh:
                f = line.rstrip("\n").split("\t")
                if len(f) < 3 or not f[2].isdigit():
                    continue
                s = int(f[2])
                for k in range(4):
                    code = (s >> (16 * k)) & 0xFFFF
                    if code:
                        words[code][f[-1].split(" ")[0].strip('"')] += 1
    except OSError:
        pass
    return {c: w.most_common(1)[0][0] for c, w in words.items() if w}


def main():
    args = sys.argv[1:]
    cards = "data/cards.tsv"
    if "--cards" in args:
        i = args.index("--cards")
        cards = args[i + 1]
        del args[i:i + 2]
    if not args:
        sys.exit(__doc__)
    total = cut = 0
    games, cuts = collections.Counter(), collections.Counter()
    for path in args:
        opener = gzip.open if path.endswith(".gz") else open
        try:
            with opener(path, "rt", encoding="utf-8") as fh:
                for line in fh:
                    try:
                        d = json.loads(line)
                    except ValueError:
                        continue
                    total += 1
                    arch = d.get("arch") or []
                    for a in arch:
                        games[a] += 1
                    if not d.get("fin"):
                        cut += 1
                        for a in arch:
                            cuts[a] += 1
        except OSError:
            continue
    if not total:
        print("turn limit: no games")
        return
    names = archetype_names(cards)
    print(f"turn limit: {cut} of {total} games cut without a winner ({100 * cut / total:.1f}%)")
    worst = sorted((a for a in games if games[a] >= 20), key=lambda a: cuts[a] / games[a], reverse=True)[:5]
    for a in worst:
        if cuts[a]:
            print(f"  {names.get(a, hex(a))}: {cuts[a]} of {games[a]} games ({100 * cuts[a] / games[a]:.1f}%)")


if __name__ == "__main__":
    main()
