#!/usr/bin/env python3
"""The queue of positions Filippo answers in the app's Teach screen (engine/src/teach.h).

usage:
  teach.py build <qgame files...> [--queue review-queue.json[.gz]] [--answers FILE...] [--new 30]
           [--keep 200] [--second-decks toon,tri-brigade,unchained] [--focus teach-focus.json]
           [--cards data/cards.tsv] --out review-queue.json.gz
  teach.py stats --queue review-queue.json[.gz] [--answers FILE...]

build: the run's candidates ({"kind":"qgame"} lines: self-play's --queue-out, followall's
--examples) and the current queue in, the new queue out: {"version":1, "games":{id: replay},
"items":[...]}. About `--new` positions are added a run, by source:

  close 30%, regret 25%, second 20%, handtrap 15%, human 10%

each share scaled by how often Filippo disagreed with the engine on that source's answered
positions (a source he mostly agrees on gets fewer). One position per game, none like one already
in the queue (same decks, turn, phase and answers), "second" preferring the --second-decks (deck
name or archetype words). Answered items stay (training and the checks rebuild them, teach.h);
unanswered ones beyond the newest `--keep` drop off. --focus (the app's pin: {"decks":[words],
"src":[sources]}) puts matching candidates first.

stats: answered positions, agreement with the engine by source, waiting positions.
"""
import argparse
import collections
import gzip
import json
import os
import sys
import time

SHARES = {"close": 0.30, "regret": 0.25, "second": 0.20, "handtrap": 0.15, "human": 0.10}


def read_json(path):
    if not path or not os.path.exists(path):
        return None
    opener = gzip.open if path.endswith(".gz") else open
    with opener(path, "rt") as f:
        return json.load(f)


def read_lines(paths, want=None):
    for path in paths:
        if not os.path.exists(path):
            continue
        opener = gzip.open if path.endswith(".gz") else open
        try:
            with opener(path, "rt") as f:
                for line in f:
                    line = line.strip()
                    if not line or (want and want not in line):
                        continue
                    try:
                        yield json.loads(line)
                    except json.JSONDecodeError:
                        continue  # a line cut by a stopped job
        except (OSError, EOFError):
            continue


def latest_answers(paths):
    """The latest answer of each item id."""
    best = {}
    for i, a in enumerate(read_lines(paths)):
        if not isinstance(a, dict) or "id" not in a:
            continue
        key = (a.get("t", 0), i)
        if a["id"] not in best or best[a["id"]][0] <= key:
            best[a["id"]] = (key, a)
    return {k: v[1] for k, v in best.items()}


def archetype_names(cards):
    names = {}
    try:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import turn_cap  # noqa: E402
        names = turn_cap.archetype_names(cards)
    except Exception:
        pass
    return names


def deck_label(name, arch, names):
    n = (name or "").rsplit("/", 1)[-1]
    if n.endswith(".ydk"):
        n = n[:-4]
    return n or names.get(arch) or (hex(arch) if arch else "?")


def similar_key(item):
    return (tuple(item.get("decks", [])), item.get("turn"), item.get("phase"), tuple(sorted(item.get("labels", []))))


def agreement(queue, answers):
    """Per source: [answered, agreed with the engine]."""
    by = collections.defaultdict(lambda: [0, 0])
    for it in queue.get("items", []):
        a = answers.get(it["id"])
        if not a or a.get("skip") or not a.get("label"):
            continue
        s = by[it.get("src", "?")]
        s[0] += 1
        s[1] += a.get("label") == it.get("pick") or it.get("pick") in (a.get("also") or [])
    return by


def build(args):
    names = archetype_names(args.cards)
    queue = read_json(args.queue) or {"version": 1, "games": {}, "items": []}
    answers = latest_answers(args.answers)
    have = {it["id"] for it in queue["items"]}
    similar = {similar_key(it) for it in queue["items"]}
    focus = read_json(args.focus) or {}
    fdecks = [w.lower() for w in focus.get("decks", [])]
    fsrc = set(focus.get("src", []))
    second_words = [w.strip().lower() for w in args.second_decks.split(",") if w.strip()]

    # the run's candidates, one per game
    cands = collections.defaultdict(list)
    games = {}
    for g in read_lines(args.files, '"kind":"qgame"'):
        if g.get("kind") != "qgame" or not g.get("cands"):
            continue
        gid = g["g"]
        decks = [deck_label(n, a, names) for n, a in zip(g.get("decks") or ["", ""], g.get("arch") or [0, 0])]
        for c in g["cands"]:
            item = dict(c)
            item["id"] = f"{gid}:{c['to']}"
            item["g"] = gid
            item["decks"] = decks
            item["added"] = int(time.time())
            if item["id"] in have or similar_key(item) in similar:
                continue
            words = " ".join(decks[c.get("p", 0)].lower().split("_")[:1] + [decks[c.get("p", 0)].lower()])
            boost = 0.0
            if c["src"] == "second" and any(w in words for w in second_words):
                boost += 1.0
            if fdecks and any(w in " ".join(decks).lower() for w in fdecks):
                boost += 2.0
            if fsrc and c["src"] in fsrc:
                boost += 2.0
            item["_score"] = c.get("priority", 0) + boost
            cands[c["src"]].append(item)
            games[gid] = g["replay"]

    # shares, scaled by how often Filippo disagreed on each source
    agree = agreement(queue, answers)
    weights = {}
    for src, share in SHARES.items():
        n, ok = agree.get(src, [0, 0])
        disagree = 1 - ok / n if n >= 10 else 0.5
        weights[src] = share * (0.4 + disagree)
    total_w = sum(weights[s] for s in weights if cands.get(s)) or 1
    picked, used_games = [], set()
    for src in sorted(weights, key=lambda s: -weights[s]):
        lst = sorted(cands.get(src, []), key=lambda it: -it["_score"])
        want = round(args.new * weights[src] / total_w)
        for it in lst:
            if want <= 0:
                break
            if it["g"] in used_games or similar_key(it) in similar:
                continue
            used_games.add(it["g"])
            similar.add(similar_key(it))
            picked.append(it)
            want -= 1
    # fill up to `new` from what's left, best first
    rest = sorted((it for lst in cands.values() for it in lst), key=lambda it: -it["_score"])
    for it in rest:
        if len(picked) >= args.new:
            break
        if it["g"] in used_games or similar_key(it) in similar:
            continue
        used_games.add(it["g"])
        similar.add(similar_key(it))
        picked.append(it)
    for it in picked:
        it.pop("_score", None)
        queue["games"][it["g"]] = games[it["g"]]

    # answered items stay; the newest `keep` unanswered ones (new ones first)
    items = picked + queue["items"]
    answered = [it for it in items if it["id"] in answers]
    waiting = [it for it in items if it["id"] not in answers]
    waiting.sort(key=lambda it: -it.get("added", 0))
    waiting = waiting[: args.keep]
    for it in answered:
        it["answered"] = True  # the app doesn't ask again (answers given on another device too)
    queue["items"] = answered + waiting
    used = {it["g"] for it in queue["items"]}
    queue["games"] = {g: r for g, r in queue["games"].items() if g in used}
    queue["version"] = 1
    queue["updated"] = int(time.time())
    opener = gzip.open if args.out.endswith(".gz") else open
    with opener(args.out, "wt") as f:
        json.dump(queue, f, separators=(",", ":"))
    by = collections.Counter(it["src"] for it in picked)
    print(f"teach queue: {len(picked)} new positions ({', '.join(f'{k} {v}' for k, v in by.most_common()) or 'none'}), "
          f"{len(waiting)} waiting, {len(answered)} answered so far")
    report_agreement(agree)


def report_agreement(agree):
    n = sum(v[0] for v in agree.values())
    if not n:
        return
    ok = sum(v[1] for v in agree.values())
    print(f"  Filippo agreed with the engine on {ok} of {n} answered positions ({100 * ok / n:.0f}%): " +
          ", ".join(f"{s} {v[1]}/{v[0]}" for s, v in sorted(agree.items())))


def stats(args):
    queue = read_json(args.queue) or {"items": []}
    answers = latest_answers(args.answers)
    waiting = sum(1 for it in queue["items"] if it["id"] not in answers)
    answered = sum(1 for it in queue["items"] if it["id"] in answers)
    print(f"teach queue: {waiting} waiting, {answered} answered")
    report_agreement(agreement(queue, answers))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["build", "stats"])
    ap.add_argument("files", nargs="*")
    ap.add_argument("--queue")
    ap.add_argument("--answers", nargs="*", default=[])
    ap.add_argument("--new", type=int, default=30)
    ap.add_argument("--keep", type=int, default=200)
    ap.add_argument("--second-decks", default="toon,tri-brigade,unchained")
    ap.add_argument("--focus")
    ap.add_argument("--cards", default="data/cards.tsv")
    ap.add_argument("--out", default="review-queue.json.gz")
    args = ap.parse_args()
    build(args) if args.cmd == "build" else stats(args)


if __name__ == "__main__":
    main()
