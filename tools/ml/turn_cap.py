#!/usr/bin/env python3
"""Self-play games cut without a winner: at the turn limit (both decks bricked, a bot that keeps
passing), at the game's time limit (15 minutes: turns the bots think through very slowly) or at
4000 moves. Cut games are scored by the evaluator's win chance, not a result, so a deck cut often
has a win rate that says little.

usage: turn_cap.py <games.jsonl[.gz]> [...] [--cards data/cards.tsv]

Prints the share of games cut, and the archetypes cut most often (share of their own games). For
games logged with why they were cut ("why", since 3 Dec), how many for each reason, and what took
the bots' thinking time in them ("spent": kinds of decision, the card when they're about one
card). For games logged with where they stood ("lp", "last": the last moves, since 2 Dec), how far
the Life Points had moved, and the last moves of the cut games of the archetype cut most often.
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
    cut_games = []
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
                        if d.get("last") is not None:
                            cut_games.append(d)
                        for a in arch:
                            cuts[a] += 1
        except OSError:
            continue
    if not total:
        print("cut without a winner: no games")
        return
    names = archetype_names(cards)
    print(f"cut without a winner: {cut} of {total} games ({100 * cut / total:.1f}%)")
    worst = sorted((a for a in games if games[a] >= 20), key=lambda a: cuts[a] / games[a], reverse=True)[:5]
    for a in worst:
        if cuts[a]:
            print(f"  {names.get(a, hex(a))}: {cuts[a]} of {games[a]} games ({100 * cuts[a] / games[a]:.1f}%)")
    whys = collections.Counter(d.get("why") or "not recorded" for d in cut_games)
    if any(k != "not recorded" for k in whys):
        label = {"turns": "turn limit", "time": "time limit (15 min)", "moves": "4000 moves", "stopped": "stopped",
                 "slow": "a move cancelled"}
        print("  why: " + ", ".join(f"{label.get(k, k)} {v}" for k, v in whys.most_common()))
        spent, total_s = collections.defaultdict(lambda: [0, 0.0]), 0.0
        for d in cut_games:
            total_s += d.get("secs") or 0
            for what, n, secs in d.get("spent") or []:
                spent[what][0] += n
                spent[what][1] += secs
        if total_s > 0:
            print(f"  thinking time in the cut games ({total_s / 60:.0f} min), the kinds of decision taking most:")
            for what, (n, secs) in sorted(spent.items(), key=lambda kv: -kv[1][1])[:6]:
                print(f"    {what}: {secs / 60:.1f} min in {n} decisions ({100 * secs / total_s:.0f}%, "
                      f"{secs / max(n, 1):.1f} s each)")
    if cut_games:
        lows = collections.Counter()
        for d in cut_games:
            low = min(d.get("lp") or [8000, 8000])
            lows["no damage (both 8000)" if low >= 8000 else "lowest LP over 4000" if low > 4000 else
                 "lowest LP 2001-4000" if low > 2000 else "lowest LP 2000 or less"] += 1
        print(f"  where the {len(cut_games)} cut games with their last moves stood: " +
              ", ".join(f"{k} {v}" for k, v in lows.most_common()))
        top = worst[0] if worst and cuts[worst[0]] else None
        shown = [d for d in cut_games if top is None or top in (d.get("arch") or [])][:3]
        for d in shown:
            why = f", {d['why']}" if d.get("why") else ""
            print(f"  cut game {d.get('g')} ({' vs '.join(names.get(a, hex(a)) for a in d.get('arch') or [])}, "
                  f"turn {d.get('turns')}{why}, LP {d.get('lp')}, win chance P0 {d.get('z0', 0.5):.2f}), last moves:")
            for m in (d.get("last") or [])[-12:]:
                print(f"    {m}")


if __name__ == "__main__":
    main()
