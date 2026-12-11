#!/usr/bin/env python3
"""The format's decks for learning: picked from the last weeks' tournament top cuts.

usage: meta.py --out-decks format/ --out-lists lists.json --report meta_report.json
               [--weeks 2] [--by-results 3] [--by-usage 5] [--include NAME ...] [--include-weeks 26]
               [--banlist auto|YYYY-MM-DD] [--banlist-default YYYY-MM-DD] [--cache pages.json]

Reads YGOPRODeck's "Tournament Meta Decks" (TCG top cuts: deck, tournament, placement, players,
date, the lists) for the last --weeks weeks, and groups them by archetype (YGOPRODeck's deck
name, e.g. "Ars Magna Elfnote").

  results: each top-cut list scores its placement (Winner 4, Runner-Up 3, Top 4 2, Top 8 1,
           lower 0.5), times the event's size (1 + log2(players / 32), at least 0.5), so a win at
           a 400-player Open counts more than at a 30-player regional
  usage:   how many top-cut lists the archetype had

The decks are the --by-results best archetypes by results, then the --by-usage most used of
the others. --include names an archetype Filippo wants learned (YGOPRODeck's deck name, its words in any
order, e.g. "Branded Despia" for their "Despia Branded"): its best list of the last --include-weeks weeks takes the place of the last
usage pick (none found: the usual decks; its lists join the deck library too). With --banlist,
only its lists from the current TCG Forbidden & Limited List on count: "auto" reads the list's
date from Konami's page (yugioh-card.com/en/limited/), else --banlist-default. Each is written as
one .ydk: its best scoring list (the most recent on a tie). With --keep-names, a list whose cards
are the same as a .ydk already in that folder (the repo's decks/) keeps that file's name: a list
YGOPRODeck dates only as "1 week ago" got a new date, and so a new name, every day (11 Dec: the
same Elfnote and Unchained lists renamed daily, and each rename reset their opening books). All
the window's lists go to --out-lists, for the deck library the bots guess opponents from
(decklib.py). With fewer than 3 archetypes found (no network, the site changed) it writes
nothing and exits 1, so the pipeline keeps the decks it has.
"""
import argparse
import collections
import datetime
import json
import math
import os
import re
import sys
import time
import urllib.parse
import urllib.request

API = "https://ygoprodeck.com/api/decks/getDecks.php"
UA = "Yu-Gi-Oh-Engine learning pipeline (github.com/0megaXP/Yu-Gi-Oh-Engine)"
PLACE = [("winner", 4), ("1st", 4), ("runner", 3), ("2nd", 3), ("top 4", 2), ("top4", 2), ("top 8", 1), ("top8", 1)]


def fetch(offset, limit):
    q = urllib.parse.urlencode({"_sft_category": "Tournament Meta Decks", "offset": offset, "limit": limit})
    req = urllib.request.Request(API + "?" + q, headers={"User-Agent": UA, "Accept": "application/json"})
    with urllib.request.urlopen(req, timeout=60) as r:
        data = json.loads(r.read().decode("utf-8"))
    if isinstance(data, dict):  # {"data": [...]} or similar
        for k in ("data", "decks", "results"):
            if isinstance(data.get(k), list):
                return data[k]
        return []
    return data if isinstance(data, list) else []


def cards(v):
    if isinstance(v, list):
        items = v
    elif isinstance(v, str):
        try:
            items = json.loads(v)
            if not isinstance(items, list):
                items = [items]
        except ValueError:
            items = re.split(r"[,\s]+", v)
    else:
        return []
    out = []
    for x in items:
        s = str(x).strip().strip('"')
        if s.isdigit():
            out.append(int(s))
    return out


def when(d, today):
    for k in ("tournamentDate", "tournament_date", "event_date", "submit_date", "date"):
        v = d.get(k)
        if not v:
            continue
        v = str(v)
        m = re.match(r"(\d{4})-(\d{2})-(\d{2})", v)
        if m:
            return datetime.date(int(m[1]), int(m[2]), int(m[3]))
        m = re.match(r"(\d+|an?|one)\s+(day|week|month|hour|minute)s?\s+ago", v.strip().lower())
        if m:
            n = 1 if m[1] in ("a", "an", "one") else int(m[1])
            days = {"day": 1, "week": 7, "month": 30, "hour": 0, "minute": 0}[m[2]] * n
            return today - datetime.timedelta(days=days)
    return None


def placement_points(p):
    p = str(p or "").lower()
    for key, pts in PLACE:
        if key in p:
            return pts
    return 0.5


def players(d):
    for k in ("tournamentPlayerCount", "players", "player_count"):
        m = re.search(r"\d+", str(d.get(k) or ""))
        if m:
            return int(m.group())
    return 32


def tcg(d):
    text = " ".join(str(d.get(k) or "") for k in ("format", "deck_name", "tournamentName", "category")).lower()
    return not any(x in text for x in ("ocg", "master duel", "genesys", "goat", "edison", "speed duel", "rush"))


BANLIST_URL = "https://www.yugioh-card.com/en/limited/"
MONTHS = ["january", "february", "march", "april", "may", "june", "july", "august", "september", "october",
          "november", "december"]


def banlist_date(text):
    """The date the current TCG list took effect, from Konami's page: its wording ("Effective from
    October 19, 2026", HTML tags and entities taken out), else the newest of its links to the
    dated lists (".../limited/list_2026-10-19/")."""
    plain = re.sub(r"&nbsp;|&#160;|\xa0", " ", re.sub(r"<[^>]+>", " ", text)).lower()
    m = re.search(r"effective from\s+([a-z]+)\s+(\d{1,2})(?:st|nd|rd|th)?,?\s+(\d{4})", plain)
    if m and m[1] in MONTHS:
        return datetime.date(int(m[3]), MONTHS.index(m[1]) + 1, int(m[2]))
    dates = [datetime.date.fromisoformat(x) for x in re.findall(r"limited/list_(\d{4}-\d{2}-\d{2})", text)]
    today = datetime.date.today()
    dates = [d for d in dates if d <= today]  # (a list announced for later isn't in effect yet)
    return max(dates) if dates else None


def fetch_banlist_date():
    try:
        req = urllib.request.Request(BANLIST_URL, headers={"User-Agent": UA})
        with urllib.request.urlopen(req, timeout=30) as r:
            return banlist_date(r.read().decode("utf-8", "replace"))
    except Exception as e:  # network, site change
        print(f"banlist page: {e}", file=sys.stderr)
        return None


def ydk_cards(path):
    """The (main, extra, side) of a .ydk, each sorted: what tells two lists apart (not their header)."""
    parts, cur = {"main": [], "extra": [], "side": []}, None
    for line in open(path, encoding="utf-8"):
        line = line.strip()
        if line.startswith("#main"):
            cur = "main"
        elif line.startswith("#extra"):
            cur = "extra"
        elif line.startswith("!side"):
            cur = "side"
        elif line and cur and line.isdigit():
            parts[cur].append(int(line))
    return tuple(tuple(sorted(parts[k])) for k in ("main", "extra", "side"))


def kept_names(folder):
    """The cards of each .ydk in `folder` -> its file name."""
    out = {}
    if folder and os.path.isdir(folder):
        for n in sorted(os.listdir(folder)):
            if n.endswith(".ydk"):
                out.setdefault(ydk_cards(os.path.join(folder, n)), n)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-decks", required=True)
    ap.add_argument("--out-lists", required=True)
    ap.add_argument("--report", required=True)
    ap.add_argument("--weeks", type=int, default=2)
    ap.add_argument("--by-results", type=int, default=3)
    ap.add_argument("--by-usage", type=int, default=5)
    ap.add_argument("--include", action="append", default=[], help="an archetype to learn anyway (its best list)")
    ap.add_argument("--include-weeks", type=int, default=26)
    ap.add_argument("--banlist", help="only lists of the current Forbidden & Limited List count for --include: "
                                      "'auto' (Konami's page) or its date")
    ap.add_argument("--banlist-default", help="the list's date when 'auto' can't read the page")
    ap.add_argument("--cache", help="read the pages from this file instead of the site (tests)")
    ap.add_argument("--keep-names", help="a folder of the current .ydk files: a list with the same cards keeps its name")
    a = ap.parse_args()
    today = datetime.date.today()
    since = today - datetime.timedelta(weeks=a.weeks)
    # (an included archetype is looked for further back: the pages are read up to there)
    reach = today - datetime.timedelta(weeks=max(a.weeks, a.include_weeks if a.include else 0))
    # an included archetype's lists: from the current Forbidden & Limited List on (Filippo, 9 Dec)
    banlist = None
    if a.banlist == "auto":
        banlist = fetch_banlist_date()
        if banlist is None and a.banlist_default:
            banlist = datetime.date.fromisoformat(a.banlist_default)
            print(f"banlist: Konami's page not read, using {banlist}", file=sys.stderr)
    elif a.banlist:
        banlist = datetime.date.fromisoformat(a.banlist)
    if banlist:
        print(f"banlist: the current Forbidden & Limited List took effect on {banlist}", file=sys.stderr)
    rows = []
    if a.cache:
        rows = json.load(open(a.cache))
    else:
        limit, offset = 50, 0
        for _ in range(40 if not a.include else 160):
            try:
                page = fetch(offset, limit)
            except Exception as e:  # network, site change
                print(f"fetch failed at offset {offset}: {e}", file=sys.stderr)
                break
            if not page:
                break
            rows += page
            dates = [when(d, today) for d in page]
            if all(x is not None and x < reach for x in dates):
                break  # past the window (newest first)
            offset += len(page)
            time.sleep(1.0)
    lists, seen = [], set()
    older = []  # lists of the included archetypes from before the window
    # (names match whatever the word order: YGOPRODeck calls Branded Despia "Despia Branded")
    norm = lambda n: " ".join(sorted(str(n).lower().split()))
    wanted = [norm(w) for w in a.include if w.strip()]
    for d in rows:
        if not tcg(d):
            continue
        day = when(d, today)
        if day is None or day < reach:
            continue
        if day < since and norm(d.get("deck_name") or "") not in wanted:
            continue
        if day < since and banlist and day < banlist:
            continue  # (an included archetype's list from an earlier Forbidden & Limited List)
        main_deck = cards(d.get("main_deck"))
        if len(main_deck) < 40:
            continue
        key = d.get("deckNum") or (d.get("deck_name"), d.get("tournamentName"), d.get("tournamentPlayerName"))
        if str(key) in seen:
            continue
        seen.add(str(key))
        size = players(d)
        (lists if day >= since else older).append({
            "archetype": str(d.get("deck_name") or "?").strip(),
            "player": str(d.get("tournamentPlayerName") or "").strip(),
            "event": str(d.get("tournamentName") or "").strip(),
            "placement": str(d.get("tournamentPlacement") or "").strip(),
            "players": size,
            "date": day.isoformat(),
            "points": placement_points(d.get("tournamentPlacement")) * max(0.5, 1 + math.log2(size / 32)),
            "main": main_deck, "extra": cards(d.get("extra_deck")), "side": cards(d.get("side_deck")),
        })
    by = collections.defaultdict(list)
    for l in lists:
        by[l["archetype"]].append(l)
    results = sorted(by, key=lambda k: (-sum(l["points"] for l in by[k]), -len(by[k]), k))
    usage = sorted(by, key=lambda k: (-len(by[k]), -sum(l["points"] for l in by[k]), k))
    if len(by) < 3:
        print(f"only {len(by)} archetypes in {len(rows)} rows: keeping the current decks", file=sys.stderr)
        sys.exit(1)
    pick_r = results[:a.by_results]
    pick_u = [k for k in usage if k not in pick_r][:a.by_usage]
    # the included archetypes (matched by name, any case), each in place of the last usage pick
    included = []
    for w in wanted:
        names = [k for k in set(by) | {l["archetype"] for l in older} if norm(k) == w]
        if not names:
            print(f"--include {w!r}: no list in the last {a.include_weeks} weeks' top cuts" +
                  (f" since the Forbidden & Limited List of {banlist}" if banlist else ""), file=sys.stderr)
            continue
        k = names[0]
        if k in pick_r or k in pick_u:
            continue
        by[k] = by.get(k, []) + [l for l in older if l["archetype"] == k]
        lists += [l for l in older if l["archetype"] == k]  # (the deck library meets it too)
        if pick_u:
            pick_u.pop()
        included.append(k)
    os.makedirs(a.out_decks, exist_ok=True)
    known = kept_names(a.keep_names)
    chosen = []
    for k in pick_r + pick_u + included:
        best = max(by[k], key=lambda l: (l["points"], l["date"]))
        slug = re.sub(r"[^a-z0-9]+", "-", k.lower()).strip("-")
        who = re.sub(r"[^a-z0-9]+", "-", (best["player"].split() or ["player"])[-1].lower()).strip("-") or "player"
        name = f"{slug}_{who}_{best['date']}.ydk"
        same = known.get((tuple(sorted(int(c) for c in best["main"])), tuple(sorted(int(c) for c in best["extra"])),
                          tuple(sorted(int(c) for c in best["side"]))))
        if same and same.startswith(f"{slug}_{who}_"):
            name = same  # (the same list: its name, and so its book and data, kept)
        with open(os.path.join(a.out_decks, name), "w", encoding="utf-8") as f:
            f.write(f"#created by Yu-Gi-Oh! Engine — {k}, {best['player']}, {best['event']} {best['placement']} "
                    f"({best['date']}), via YGOPRODeck\n#main\n")
            f.write("".join(f"{c}\n" for c in best["main"]))
            f.write("#extra\n" + "".join(f"{c}\n" for c in best["extra"]))
            f.write("!side\n" + "".join(f"{c}\n" for c in best["side"]))
        chosen.append({"archetype": k, "why": "results" if k in pick_r else "included" if k in included else "usage", "file": name,
                       "results": round(sum(l["points"] for l in by[k]), 2), "lists": len(by[k])})
    json.dump({"version": 1, "since": since.isoformat(), "lists": [
        {"name": f"{l['archetype']} ({l['player']}, {l['event']} {l['placement']})", "main": l["main"], "weight": 1}
        for l in lists]}, open(a.out_lists, "w"), separators=(",", ":"))
    rep = {"since": since.isoformat(), "banlist": banlist.isoformat() if banlist else None, "rows": len(rows), "lists": len(lists), "archetypes": len(by), "decks": chosen,
           "by_results": [[k, round(sum(l["points"] for l in by[k]), 2)] for k in results[:8]],
           "by_usage": [[k, len(by[k])] for k in usage[:10]]}
    json.dump(rep, open(a.report, "w"), indent=1)
    print(json.dumps(rep, indent=1))


if __name__ == "__main__":
    main()
