#!/usr/bin/env bash
# Desktop checks: CLI on the examples, JSON API, and the JNI bridge through Java.
# Needs tools/bootstrap.sh to have run. Usage: tools/test.sh
set -euo pipefail
trap 'echo "test.sh: failed at line $LINENO: $BASH_COMMAND" >&2' ERR
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
OUT="$ROOT/build-test"
mkdir -p "$OUT"

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build -j
cmake -S . -B build-jni -DCMAKE_BUILD_TYPE=Release -DYGOE_BUILD_JNI=ON -DYGOE_BUILD_CLI=OFF >/dev/null
cmake --build build-jni -j

echo "== exact checks on positions built by hand (engine/cli/unit.cpp)"
build/ygoe-cli unit > "$OUT/unit.txt" || { cat "$OUT/unit.txt"; exit 1; }
echo "== the Learn workflow's gate (tools/ml/gate.py): chained runs go at once, the hourly backup waits for an hour without runs"
python3 - <<'PY'
import datetime, sys
sys.path.insert(0, "tools/ml")
import gate
now = datetime.datetime(2026, 12, 1, 16, 0, tzinfo=datetime.timezone.utc)
done = {"id": 3, "status": "completed", "run_started_at": "2026-12-01T10:00:00Z", "updated_at": "2026-12-01T15:00:00Z"}
parent = {"id": 4, "status": "in_progress", "run_started_at": "2026-12-01T11:00:00Z", "updated_at": "2026-12-01T15:59:00Z"}
me = {"id": 5, "status": "in_progress", "run_started_at": "2026-12-01T15:59:00Z", "updated_at": "2026-12-01T15:59:00Z"}
d = gate.decide([done, parent, me], 5, 4, True, "workflow_dispatch", now)
assert d["go"] and d["wait"] == 0, d                    # chained: at once (the parent still finishing)
d = gate.decide([done, parent, me], 5, 0, False, "schedule", now)
assert not d["go"], d                                   # hourly, a run going: no
d = gate.decide([done, me], 5, 0, False, "schedule", now)
assert d["go"] and d["ended"] == 60, d                  # hourly, the last ended an hour ago: go
quick = dict(parent, run_started_at="2026-12-01T15:50:00Z")
d = gate.decide([quick, me], 5, 4, True, "workflow_dispatch", now)
assert d["go"] and d["wait"] == 3600, d                 # the run before failed early: an hour first
lost = {"id": 6, "status": "queued", "created_at": "2026-12-01T14:00:00Z", "run_started_at": "2026-12-01T14:00:00Z",
        "updated_at": "2026-12-01T14:00:00Z"}
d = gate.decide([done, lost, me], 5, 0, False, "schedule", now)
assert d["go"] and d["stuck"] == [6] and d["busy"] == 0, d   # queued 2 hours, never started: stuck, not going
fresh = dict(lost, created_at="2026-12-01T15:55:00Z", run_started_at="2026-12-01T15:55:00Z")
d = gate.decide([done, fresh, me], 5, 0, False, "schedule", now)
assert not d["go"] and d["busy"] == 1, d                # queued 5 minutes: about to start
PY
echo "== the train job's check (tools/ml/check.py): what predicts better goes to the arena, the evaluator settings' proposal too"
rm -rf "$OUT/check" && mkdir -p "$OUT/check/data" "$OUT/check/tools/ml"
cp tools/ml/eval_params.json "$OUT/check/tools/ml/"
( cd "$OUT/check"
  echo '{"net_logloss":0.60,"base_logloss":0.65}' > report.json
  echo '{"policy_logloss":0.9,"init_logloss":1.0,"rules_logloss":1.1,"human_validation_examples":5,"human_policy_logloss":1.2,"human_init_logloss":1.0,"selfplay_policy_logloss":0.8,"selfplay_init_logloss":0.8}' > policy_report.json
  echo '{}' > ne_report.json
  echo '{"layers":[]}' > new_net.json; echo '{}' > new_policy.json
  GITHUB_OUTPUT=out.txt python3 ../../tools/ml/check.py > check.txt
  python3 -c "
import json
c = json.load(open('candidate/changed.json'))
assert c['value_net'] and not c['policy'] and c['eval_params'], c   # the policy predicts real moves worse: not tested
assert 'arena=yes' in open('out.txt').read()"
  cp tools/ml/eval_params.json data/eval_params.json && rm -rf candidate
  GITHUB_OUTPUT=out.txt python3 ../../tools/ml/check.py > check.txt
  python3 -c "import json; assert not json.load(open('candidate/changed.json'))['eval_params']" )
echo "== CLI analyze (practice)"
build/ygoe-cli analyze examples/angelechy_first_practice.txt --iterations 300 --verify-iterations 80 --lines 1 > "$OUT/practice.txt"
grep -q "^#1 " "$OUT/practice.txt"
echo "== CLI analyze (real)"
build/ygoe-cli analyze examples/angelechy_first_real.txt --iterations 300 --no-verify --lines 1 --samples 4 > "$OUT/real.txt"
grep -q "^#1 " "$OUT/real.txt"
echo "== CLI profile / side"
build/ygoe-cli profile examples/decks/elfnote_koller_wien_2026-11.ydk > /dev/null
build/ygoe-cli side examples/decks/elfnote_koller_wien_2026-11.ydk examples/decks/angelechy_luna_mardelplata_2026-11.ydk | grep -q "Going second"
echo "== bridges (reach.h): Elfnote joins its Power Patron cards"
build/ygoe-cli bridges examples/decks/elfnote_koller_wien_2026-11.ydk --reach data/reach.tsv | grep -q '"bridges":\[{'
echo "== triggers (trigger.h): Artmage Diactorus floats when destroyed"
build/ygoe-cli triggers 27184601 | grep -q "destroyed from the Monster Zone"
echo "== learning in the engine: self-play positions, then the C++ trainer (nettrain.h)"
build/ygoe-cli selfplay examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --games 3 --iterations 20 --turns 4 --seed 2 --out "$OUT/learn-pos.jsonl" > /dev/null
build/ygoe-cli train-net "$OUT/learn-pos.jsonl" --out "$OUT/learn-net.json" --epochs 5 > "$OUT/learn-train.txt"
grep -q '"net_logloss"' "$OUT/learn-train.txt"
# (to a file first: `| head -1` closes the pipe early, which fails the script under pipefail)
build/ygoe-cli netcheck "$OUT/learn-net.json" "$OUT/learn-pos.jsonl" > "$OUT/netcheck.txt"
head -1 "$OUT/netcheck.txt" | grep -qE '^-?[0-9]'
echo "== the app's training modes: the format's games and deeper combo lines, saved as they finish"
python3 - "$OUT" <<'PY'
import json, os, sys
def ydk(p):
    parts, cur = {"main": [], "extra": [], "side": []}, "main"
    for l in open(p):
        l = l.strip()
        if l in ("#main", "#extra"): cur = l[1:]
        elif l == "!side": cur = "side"
        elif l.isdigit(): parts[cur].append(int(l))
    return parts
decks = [dict(ydk(p), name=p) for p in ("examples/decks/angelechy_luna_mardelplata_2026-11.ydk", "examples/decks/elfnote_koller_wien_2026-11.ydk")]
out = sys.argv[1]
json.dump({"task": "contribute", "dir": out + "/contrib", "minutes": 1, "iterations": 20, "turns": 4, "decks": decks}, open(out + "/contrib.json", "w"))
json.dump({"task": "deepen", "dir": out + "/deepen", "minutes": 1, "iterations": 60, "hands": 1, "decks": decks[:1]}, open(out + "/deepen.json", "w"))
# testing a candidate: the current move policy against itself (any part with a model)
parts = [{"part": "policy", "hash": "h1", "model": open("data/policy.json").read()}] if os.path.exists("data/policy.json") else []
parts.append({"part": "eval_params", "hash": "h2", "model": "{}"})
json.dump({"task": "arena", "dir": out + "/arena", "minutes": 1, "iterations": 20, "turns": 4, "decks": decks, "parts": parts}, open(out + "/arena.json", "w"))
PY
build/ygoe-cli json analyze "$OUT/contrib.json" | grep -q '"games":[1-9]'
# each game's non-engine cards too, as the nightly self-play writes them (--games-out)
grep -q '"arch":\[' "$OUT/contrib/games.jsonl"
[ -s "$OUT/contrib/positions.jsonl" ]
build/ygoe-cli json analyze "$OUT/deepen.json" | grep -q '"batches":[1-9]'
ls "$OUT/deepen/newpieces/"*.json > /dev/null
build/ygoe-cli json analyze "$OUT/arena.json" | grep -q '"pairs":[1-9]'
grep -q '"hash":"h[12]","pair":' "$OUT/arena/arena_pairs.jsonl"
build/ygoe-cli pool-merge "$OUT/none.json" "$OUT/deepen/newpieces/"*.json --out "$OUT/pool.json" | grep -q "shared pool"
echo "== training: a game past its time limit is cut, and its last moves are kept"
YGOE_GAME_SECONDS=5 build/ygoe-cli learn examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --dir "$OUT/slow" --minutes 0.5 --iterations 40 --turns 12 > /dev/null 2>&1
grep -q '"timed_out":true' "$OUT/slow/slow_games.jsonl"
grep -q '"last_moves":\["turn' "$OUT/slow/slow_games.jsonl"
echo "== a card script that would run for hours doesn't hang the bot (Toon Black Luster Soldier)"
# (whether the search reaches the runaway script depends on the learned models, which the Learn
# runs change; the stop itself is checked on the Revolt replay below, which always reaches it)
YGOE_LOG=1 timeout 400 build/ygoe-cli simreplay examples/sim_stuck_toon_bls.json --at 34 --bot normal --iterations 240 \
  > "$OUT/tbls.txt" 2> "$OUT/tbls.err"
grep -q "> P0 chain:" "$OUT/tbls.txt"
echo "== the line after a given first play (ygoe-cli openers), and the first plays against the opponent's hand traps"
# each way to start the turn gets its own planned line (searches from just after it, the planner from
# the best few); analyze --openers judges them against the hand traps sampled in the opponent's hand
build/ygoe-cli openers examples/elfnote_lucina_regina.txt --only "Special Summon Elfnote Lucina" --repeat 1 --plan-seconds 3 \
  --iterations 600 > "$OUT/openers.txt" 2>/dev/null
cat "$OUT/openers.txt"
grep -q "Special Summon Elfnote Lucina from hand .* mean 0\.[3-9]" "$OUT/openers.txt"
build/ygoe-cli analyze examples/elfnote_lucina_regina.txt --iterations 600 --seconds 30 --no-verify --openers 8 --lines 2 \
  > "$OUT/openers_an.txt" 2>/dev/null
grep -q "against their hand traps:" "$OUT/openers_an.txt"
grep -q "Ash Blossom & Joyous Spring (" "$OUT/openers_an.txt"

echo "== the format's decks (meta.py): an included archetype takes the last usage pick"
python3 - "$OUT/meta-cache.json" <<'PY'
import json, sys, datetime
t = datetime.date.today()
def row(name, days, place, player):
    return {"deck_name": name, "tournamentName": "Regional", "tournamentPlacement": place, "tournamentPlayerName": player,
            "tournamentDate": (t - datetime.timedelta(days=days)).isoformat(), "main_deck": json.dumps([1000 + i for i in range(40)]),
            "extra_deck": "[]", "side_deck": "[]", "deckNum": f"{name}-{player}-{days}"}
rows = [row(n, 3 + k, "Top 8", f"p{i}{k}") for i, (n, c) in enumerate(zip("ABCDEFGHI", range(9, 0, -1))) for k in range(c)]
rows += [row("Despia Branded", 60, "Top 4", "Despia One"), row("Despia Branded", 90, "Winner", "Despia Two")]  # (YGOPRODeck's order)
json.dump(rows, open(sys.argv[1], "w"))
PY
# (a run on another day leaves lists under other names: start empty)
rm -rf "$OUT/meta1" "$OUT/meta2"
python3 tools/ml/meta.py --out-decks "$OUT/meta1" --out-lists "$OUT/meta1.json" --report "$OUT/meta1r.json" --cache "$OUT/meta-cache.json" > /dev/null
python3 tools/ml/meta.py --out-decks "$OUT/meta2" --out-lists "$OUT/meta2.json" --report "$OUT/meta2r.json" --cache "$OUT/meta-cache.json" \
  --include "Branded Despia" > /dev/null
python3 - "$OUT" <<'PY'
import json, os, sys
o = sys.argv[1]
d1 = sorted(os.listdir(o + "/meta1")); d2 = sorted(os.listdir(o + "/meta2"))
assert len(d1) == 8 and len(d2) == 8, (d1, d2)
assert any(x.startswith("h_") for x in d1) and not any(x.startswith("h_") for x in d2), (d1, d2)  # the last usage pick
assert any(x.startswith("despia-branded_two_") for x in d2), d2  # its best list (the win), from before the 2 weeks
r = json.load(open(o + "/meta2r.json"))
assert [d["why"] for d in r["decks"]].count("included") == 1, r["decks"]
assert sum("Despia Branded" in x["name"] for x in json.load(open(o + "/meta2.json"))["lists"]) == 2
print("  included:", [d["file"] for d in r["decks"] if d["why"] == "included"])
PY
# --keep-names: a list with the same cards as one already there keeps that name (11 Dec: lists dated
# "1 week ago" got a new date, so a new name and a reset book, every day); a changed list doesn't
mkdir -p "$OUT/keep"
k=$(ls "$OUT/meta1" | grep "^a_")
sed "s/^#created.*/#created old header/" "$OUT/meta1/$k" > "$OUT/keep/${k%_*}_2000-01-01.ydk"
b0=$(ls "$OUT/meta1" | grep "^b_")
sed "s/^1000$/1999/" "$OUT/meta1/$b0" > "$OUT/keep/${b0%_*}_2000-01-01.ydk"
python3 tools/ml/meta.py --out-decks "$OUT/meta4" --out-lists "$OUT/meta4.json" --report "$OUT/meta4r.json" --cache "$OUT/meta-cache.json" \
  --keep-names "$OUT/keep" > /dev/null
ls "$OUT/meta4" | grep -qx "${k%_*}_2000-01-01.ydk"
ls "$OUT/meta4" | grep -qx "$b0"
# --banlist: only its lists from the current Forbidden & Limited List (here 75 days ago: the Top 4 of
# 60 days ago counts, the win of 90 days ago doesn't); the date read from Konami's page's wording
b=$(python3 -c "import datetime; print(datetime.date.today() - datetime.timedelta(days=75))")
python3 tools/ml/meta.py --out-decks "$OUT/meta3" --out-lists "$OUT/meta3.json" --report "$OUT/meta3r.json" --cache "$OUT/meta-cache.json" \
  --include "Branded Despia" --banlist "$b" > /dev/null 2>&1
ls "$OUT/meta3" | grep -q "^despia-branded_one_"
python3 -c "
import sys; sys.path.insert(0, 'tools/ml'); import meta, datetime
assert meta.banlist_date('<p>Effective from October 19, 2026</p>') == datetime.date(2026, 10, 19)
assert meta.banlist_date('<p>Effective&nbsp;from <b>October</b> 19, 2026</p>') == datetime.date(2026, 10, 19)
assert meta.banlist_date('<a href=\"/en/limited/list_2026-09-21/\">x</a><a href=\"/en/limited/list_2026-10-19/\">') == datetime.date(2026, 10, 19)
assert meta.banlist_date('nothing here') is None"

echo "== the opening book (book.h): the hands' keys, an entry built, the bot looking its hand up"
build/ygoe-cli book-keys examples/decks/elfnote_koller_wien_2026-11.ydk --top 3 --samples 4000 > "$OUT/book-keys.txt" 2>/dev/null
cat "$OUT/book-keys.txt"
grep -q "keys from 4000 sampled hands" "$OUT/book-keys.txt"
grep -qE "^ +1  exact .*Elfnote" "$OUT/book-keys.txt"
# (--build-seed: the filler is drawn per build, and at 8 seconds what is found depends on it)
build/ygoe-cli book examples/decks/elfnote_koller_wien_2026-11.ydk --only "Elfnote Lucina" --per-key 8 --iterations 600 \
  --build-seed 1 --out "$OUT/book.json" 2>/dev/null | tail -2
python3 -c "import json,sys; b=json.load(open(sys.argv[1])); e=b['entries']; assert len(e)==1 and e[0]['lines'] and e[0]['lines'][0]['steps'], e" "$OUT/book.json"
# version 2-3 (10 Dec): the filler, drawn from the deck's non-engine cards, can be played, but its hand
# traps aren't activated going first; and no line Sets a Spell to activate it later
python3 -c "
import json,sys
b=json.load(open(sys.argv[1])); e=b['entries'][0]; assert b['v']==4, b.get('v')
fill=set(e['filler'])-set(e['key'])
HT=('Ash Blossom','Effect Veiler','Ghost Ogre','Droll','Mulcharmy')
bad=[s['l'] for l in e['lines'] for s in l['steps'] if s.get('p')==0 and s.get('t')==1 and s.get('o')==2 and s.get('k')==6 and any(h in s['l'] for h in HT)]
assert not bad, bad
# version 3: the lines hold the opponent's passes only (their plays were one sample's)
ok=lambda x: x in (\"Don't respond\",'Done selecting','Cancel') or x.startswith(\"Don't use\") or x.startswith('No:')
opp=[s['l'] for l in e['lines'] for s in l['steps'] if s.get('p')==1 and not ok(s['l'])]
assert not opp, opp
for l in e['lines']:
    st=[s for s in l['steps'] if s.get('p')==0 and s.get('t')==1]
    sets=[s['c'] for s in st if s.get('k')==5 and s.get('o')==2]  # (kinds: OptKind, 5 SSet, 6 Activate; 2 hand, 8 S/T Zone)
    assert not any(s.get('k')==6 and s.get('o')==8 and s.get('c') in sets for s in st), l['first']" "$OUT/book.json"
# seed 6: a hand with Lucina and two other engine cards: the entry for part of it is found (one build:
# not settled, so the test asks for unsettled entries too)
YGOE_BOOK_UNSETTLED=1 YGOE_BOT_DEBUG=1 timeout 300 build/ygoe-cli duel examples/decks/elfnote_koller_wien_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --bot0 normal --bot1 normal --turns 1 --seed 6 --book0 "$OUT/book.json" > /dev/null 2> "$OUT/book-duel.err"
grep -m3 "opening book" "$OUT/book-duel.err"
# (an entry for part of the hand whose line passes isn't taken: then "no entry", 10 Dec)
if python3 -c "import json,sys; sys.exit(json.load(open(sys.argv[1]))['entries'][0]['lines'][0]['first'] == 'Go to End Phase')" "$OUT/book.json"; then
  grep -q "opening book, P0: 3 engine cards in hand, an entry for 1 of them" "$OUT/book-duel.err"
else
  grep -q "opening book, P0: 3 engine cards in hand, no entry" "$OUT/book-duel.err"
fi
# a new list of the deck carries the book over (--carry): entries whose hand cards are all still in it
# (the same cards under a new name: the book kept whole, 11 Dec; a list with a card changed: carried)
build/ygoe-cli book-keys examples/decks/elfnote_koller_wien_2026-11.ydk --top 0 --samples 4000 --book "$OUT/book.json" --carry \
  2>/dev/null | grep "carried over" | tee "$OUT/carry.txt"
grep -q "the same cards (a renamed list), the book kept whole" "$OUT/carry.txt"
sed '0,/^!side/s/^!side/97268402\n!side/' examples/decks/elfnote_koller_wien_2026-11.ydk > "$OUT/plus-one.ydk"
grep -q "^!side" "$OUT/plus-one.ydk" || echo 97268402 >> "$OUT/plus-one.ydk"
build/ygoe-cli book-keys "$OUT/plus-one.ydk" --top 0 --samples 4000 --book "$OUT/book.json" --carry \
  2>/dev/null | grep "carried over" | tee "$OUT/carry.txt"
grep -q ": 1 of 1 entries" "$OUT/carry.txt"
# lines named by the key's first play: one opening with a filler body (Effect Veiler) and one without
# are one opening (11 Dec); a line activating the filler's hand trap is dropped (Junoldo's Ash)
python3 -c "
import json,sys
b=json.load(open(sys.argv[1])); e=b['entries'][0]; k=e['key'][0]
st=lambda l,c,kind: {'p':0,'t':1,'k':kind,'l':l,'c':c,'o':2}
luc=[st('Special Summon Elfnote Lucina from hand',k,2)]
mk=lambda first,steps,held: {'first':first,'clean':held,'held':held,'builds':2,'wins':1,'held_sum':2*held,'clean_sum':2*held,'steps':steps,'hits':[]}
e['builds']=2
e['lines']=[mk('Normal Summon Effect Veiler',[st('Normal Summon Effect Veiler',97268402,1)]+luc,0.8),
            mk('Special Summon Elfnote Lucina from hand',luc,0.7),
            mk('Go to End Phase',[{'p':0,'t':1,'k':9,'l':'Go to End Phase'},{'p':0,'t':7,'k':6,'l':'Chain Ash Blossom & Joyous Spring (hand)','c':14558127,'o':2}],0.9)]
json.dump(b,open(sys.argv[2],'w'))" "$OUT/book.json" "$OUT/book-names.json"
build/ygoe-cli book examples/decks/elfnote_koller_wien_2026-11.ydk --book "$OUT/book-names.json" --only "Elfnote Lucina" --max-keys 0 \
  --out "$OUT/book-names-out.json" 2>/dev/null | grep "named by the key" | tee "$OUT/names.txt"
grep -q "1 entries' lines named by the key's first play" "$OUT/names.txt"
python3 -c "
import json,sys
e=json.load(open(sys.argv[1]))['entries'][0]; f=[l['first'] for l in e['lines']]
assert f==['Special Summon Elfnote Lucina from hand'], f
l=e['lines'][0]; assert l['wins']==2 and l['builds']==2 and abs(l['held_sum']/2-0.8)<1e-6 and l['steps'][0]['c']==97268402, l
assert not any('Ash Blossom' in s['l'] for l in e['lines'] for s in l['steps'] if s.get('p')==0), f" "$OUT/book-names-out.json"
lucina=$(python3 -c "import json,sys; print(json.load(open(sys.argv[1]))['entries'][0]['key'][0])" "$OUT/book.json")
grep -vx "$lucina" examples/decks/elfnote_koller_wien_2026-11.ydk > "$OUT/no-lucina.ydk"
build/ygoe-cli book-keys "$OUT/no-lucina.ydk" --top 0 --samples 4000 --book "$OUT/book.json" --carry 2>/dev/null | grep "carried over" | tee "$OUT/carry.txt"
grep -q ": 0 of 1 entries" "$OUT/carry.txt"
# a book from before version 2 has its entries reduced to one build each, to be confirmed (10 Dec)
python3 -c "
import json,sys
b=json.load(open(sys.argv[1])); b.pop('v'); b['entries'][0]['builds']=4
json.dump(b,open(sys.argv[2],'w'))" "$OUT/book.json" "$OUT/book-v1.json"
build/ygoe-cli book-keys examples/decks/elfnote_koller_wien_2026-11.ydk --top 0 --samples 4000 --book "$OUT/book-v1.json" 2>/dev/null \
  | grep -q "book version 1: its 1 entries reduced to one build each"
# the book's arena test is reported, never kept, and its pairs add up in their own state (arena.py)
mkdir -p "$OUT/bookarena"
for i in 1 2; do echo '{"score":0.6,"games":24,"pairs":[1,0.5,1,0.5,1,0.5,1,0.5,1,0.5,1,0.5]}' > "$OUT/bookarena/arena-book-$i.json"; done
python3 tools/ml/arena.py "$OUT/bookarena" --book-state "$OUT/bookarena/state.json" > "$OUT/bookarena/out.json"
python3 -c "import json,sys; j=json.load(open(sys.argv[1])); b=j['parts']['book']; assert b['decision']=='helps' and not j['keep'] and not b['keep'], j" "$OUT/bookarena/out.json"
# still undecided: not in the parts the keep job carries on (it copies their candidate files), its
# pairs in its own state (10 Dec: listed, the keep job failed on candidate/book.json)
for i in 1 2; do echo '{"score":0.5,"games":24,"pairs":[0.5,0.5,1,0,0.5,0.5,1,0,0.5,0.5,1,0]}' > "$OUT/bookarena/arena-book-$i.json"; done
echo '{"score":0.5,"games":24,"pairs":[0.5,0.5,1,0,0.5,0.5,1,0,0.5,0.5,1,0]}' > "$OUT/bookarena/arena-policy-1.json"
rm -f "$OUT/bookarena/state.json"
python3 tools/ml/arena.py "$OUT/bookarena" --book-state "$OUT/bookarena/state.json" --out-pending "$OUT/bookarena/pending.json" > "$OUT/bookarena/out.json"
python3 -c "
import json,sys
j=json.load(open(sys.argv[1])); p=json.load(open(sys.argv[2])); b=json.load(open(sys.argv[3]))
assert j['parts']['book']['decision']=='pending' and 'book' not in j['pending'] and 'book' not in p and j['pending']==['policy'], j
assert len(b['pairs'])==24, b" "$OUT/bookarena/out.json" "$OUT/bookarena/pending.json" "$OUT/bookarena/state.json"

echo "== a stopped card script doesn't keep running the checks it calls (Tri-Brigade Revolt, a stuck self-play game of 7 Dec)"
# the opponent answering Tri-Brigade Arms Mouser: Revolt's activation check tries every set of Beasts
# in the GY against every Tri-Brigade Link. Before patch 0007 each check it called ran on after the
# time was up, and the decision took 20-140 s here (minutes in CI: a stuck game); now a few seconds
timeout 60 build/ygoe-cli simreplay examples/sim_stuck_revolt.json --at 79 --bot normal --iterations 300 \
  > "$OUT/revolt.txt" 2> /dev/null
grep -q "> P0 chain:" "$OUT/revolt.txt"
# the stop itself, with the shortest time a script may run (a fast machine may finish within 1 s), and
# without the learned models (the positions the search reaches, and so whether one makes Revolt's check
# long, depend on them, and every Learn run changes them: it failed in CI after one did, 8 Dec)
rm -rf "$OUT/fixdata" && cp -r data "$OUT/fixdata"
rm -f "$OUT/fixdata/policy.json" "$OUT/fixdata/value_net.json" "$OUT"/fixdata/eval_params*.json "$OUT"/fixdata/nonengine_*.json
# and a fixed deck library (9 Dec's): it steers which lines the search tries, the Learn runs change it,
# and after theirs of 9 Dec the search no longer reached Revolt's check (0 stops; this one: 2 every run)
cp examples/sim_stuck_revolt.deck_library.json "$OUT/fixdata/deck_library.json"
# One search thread: with several, their timing changes which positions are tried (it failed in CI
# once on a 4-core runner, 8 Dec); on one, the same positions every time (3-4 stops in 5 runs of 5).
YGOE_THREADS=1 YGOE_SCRIPT_MS=10 YGOE_LOG=1 timeout 120 build/ygoe-cli simreplay examples/sim_stuck_revolt.json --at 79 --bot normal \
  --iterations 300 --data "$OUT/fixdata" > "$OUT/revolt10.txt" 2> "$OUT/revolt10.err"
grep -q "> P0 chain:" "$OUT/revolt10.txt"
grep -q "a card script ran too long and was stopped" "$OUT/revolt10.err"
echo "== rules from Filippo's notes (3 Dec): Set the negation first, Evil Box's timing, Ogre on Perfect Toon World, Draw Phase plays"
# a real game: Angelechy going to the End Phase with Verdict in hand Sets it first
YGOE_RULES=1 build/ygoe-cli simreplay examples/sim_set_verdict.json --at 81 --bot normal --iterations 300 > "$OUT/notes_verdict.txt" 2> "$OUT/notes_verdict_rules.txt"
grep -q "^  > P0 idle: Set Angelechy Verdict" "$OUT/notes_verdict.txt"
# Evil Box: held in the middle of the opponent's Main Phase, used in their Draw Phase to recycle Perfect Toon World
YGOE_RULES=1 build/ygoe-cli simreplay examples/sim_evil_box_hold.json --at 184 --bot normal --iterations 300 > "$OUT/notes_box1.txt" 2> "$OUT/notes_box1_rules.txt"
grep -q "^  > P1 chain: Don't respond" "$OUT/notes_box1.txt"
grep -q "^rule evil-box-timing" "$OUT/notes_box1_rules.txt"
build/ygoe-cli simreplay examples/sim_evil_box_draw.json --at 36 --bot normal --iterations 300 2> /dev/null | grep -q "^  > P0 chain: Chain Evil Box"
# Ghost Ogre on Toon World the Perfect World's search (no Funny Dark Rabbit on their field)
build/ygoe-cli simreplay examples/sim_ogre_toon_world.json --at 20 --bot normal --iterations 300 2> /dev/null | grep -q "^  > P1 chain: Chain Ghost Ogre"
# Radiant Typhoon sets up in its own Draw Phase (plays around Droll & Lock Bird)
build/ygoe-cli simreplay examples/sim_draw_phase_search.json --at 0 --bot normal --iterations 300 2> /dev/null | grep -q "^  > P0 chain: Chain Radiant Typhoon"
echo "== a hand trap is never Normal Summoned face-up for a body (Set, or kept); it still is as Synchro/Link material"
timeout 400 build/ygoe-cli simreplay examples/sim_brick_toon_angelechy.json --at 106 --bot normal --iterations 300 > "$OUT/ht_keep.txt" 2>/dev/null
YGOE_RULES=1 timeout 400 build/ygoe-cli simreplay examples/sim_toon_tribute_body.json --at 9 --bot normal --iterations 300 > "$OUT/ht_body.txt" 2> "$OUT/ht_body_rules.txt"
# (the search wants a hand trap on the field, Ghost Ogre or Ash depending on the learned network: the
# named rule turns the face-up summon into a Set or keeps it)
grep -qE "^rule hand-trap-body: Normal Summon (Ghost Ogre|Ash Blossom)" "$OUT/ht_body_rules.txt"
for f in ht_keep ht_body; do
  grep -q "^  > P0 idle: " "$OUT/$f.txt"
  if grep -q "^  > P0 idle: Normal Summon " "$OUT/$f.txt"; then echo "$f: a hand trap Normal Summoned for nothing"; exit 1; fi
done
timeout 400 build/ygoe-cli simreplay examples/sim_brick_toon_angelechy.json --at 80 --bot normal --iterations 300 > "$OUT/ht_material.txt" 2>/dev/null
grep -q "^  > P1 idle: Normal Summon Ash Blossom" "$OUT/ht_material.txt"
echo "== a hand trap with ATK attacks when that's worth more than holding it (Skull Meister, opponent's hand empty); Ash doesn't"
build/ygoe-cli boardreplay examples/board_beater_hand_trap.jsonl --line 0 --out "$OUT/beater.json"
build/ygoe-cli boardreplay examples/board_beater_hand_trap.jsonl --line 1 --out "$OUT/beater_ash.json"
timeout 600 build/ygoe-cli simreplay "$OUT/beater.json" --bot normal --iterations 300 --moves 12 --turn-end 1 > "$OUT/beater.txt" 2>/dev/null
grep -q "^\[P1\] takes 1700 LP" "$OUT/beater.txt"
timeout 600 build/ygoe-cli simreplay "$OUT/beater_ash.json" --bot normal --iterations 300 --moves 6 > "$OUT/beater_ash.txt" 2>/dev/null
grep -q "^  > P0 idle: " "$OUT/beater_ash.txt"
if grep -q "^  > P0 idle: Normal Summon Ash" "$OUT/beater_ash.txt"; then echo "Ash Normal Summoned to attack for 0"; exit 1; fi
echo "== real players' moves become policy examples, weighted by the engine's valuation (human.h)"
python3 -c "import glob,gzip,sys; f=gzip.open(sorted(glob.glob('tools/ml/inputs/*.jsonl.gz'))[0],'rt'); sys.stdout.write(''.join(f.readline() for _ in range(3)))" > "$OUT/human_in.jsonl"
build/ygoe-cli followall "$OUT/human_in.jsonl" --out "$OUT/human_pos.jsonl" --examples "$OUT/human_ex.jsonl" --example-seconds 20 > "$OUT/human.txt"
grep -q '"kind":"hexdone"' "$OUT/human_ex.jsonl"
python3 - "$OUT/human_ex.jsonl" <<'PY'
import json, sys
ex = [json.loads(l) for l in open(sys.argv[1]) if '"kind":"hex"' in l]
assert ex, "no examples"
for e in ex:
    assert len(e["o"]) == len(e["p"]) == len(e["t"]) >= 2 and sum(e["t"]) == 1, e
    assert 0.2 - 1e-9 <= e["w"] <= 2.0 + 1e-9 and e["gap"] >= 0, e
    # (the gap is written with 4 decimals: one a hair over 0.02 reads 0.0200 with its weight just under 2)
    if abs(e["gap"] - 0.02) > 1e-4:
        assert (e["gap"] <= 0.02) == (abs(e["w"] - 2.0) < 1e-6), e
print(len(ex), "examples")
PY
build/ygoe-cli policy-train "$OUT/human_ex.jsonl" "$OUT/human_ex.jsonl" --out "$OUT/human_policy.json" --report "$OUT/human_pol.json" > /dev/null
grep -q '"human_validation_examples"' "$OUT/human_pol.json"
echo "== the rules core: removing a grant effect at the End Phase doesn't free the next one being walked (patch 0006; a D/D game crashed every search)"
timeout 900 build/ygoe-cli simreplay examples/sim_dd_reset_phase.json --at 33 --bot normal --iterations 300 > "$OUT/dd_reset.txt" 2>&1
grep -q "^  > P0 idle: " "$OUT/dd_reset.txt"
echo "== self-play games cut without a winner are counted, with why and where the time went"
printf '%s\n' '{"g":"a","z0":1,"fin":1,"arch":[98]}' '{"g":"b","z0":0.5,"fin":0,"arch":[98]}' > "$OUT/games.jsonl"
python3 tools/ml/turn_cap.py "$OUT/games.jsonl" | grep -q "^cut without a winner: 1 of 2 games"
printf '%s\n' '{"g":"c","z0":0.7,"fin":0,"arch":[98],"turns":12,"lp":[8000,3500],"last":["turn 12 P0 idle: End Turn"],"why":"time","secs":900,"moves":300,"spent":[["effect yes/no: Toon World the Perfect World",120,600],["idle",40,200]]}' >> "$OUT/games.jsonl"
python3 tools/ml/turn_cap.py "$OUT/games.jsonl" > "$OUT/turn_cap.txt"
grep -q "^cut without a winner: 2 of 3 games" "$OUT/turn_cap.txt"
grep -q "^  why: time limit (15 min) 1" "$OUT/turn_cap.txt"
grep -q "^    effect yes/no: Toon World the Perfect World: 10.0 min in 120 decisions (67%, 5.0 s each)" "$OUT/turn_cap.txt"
grep -q "lowest LP 2001-4000 1" "$OUT/turn_cap.txt"
grep -q "^    turn 12 P0 idle: End Turn" "$OUT/turn_cap.txt"
echo "== self-play logs a cut game with why, its time and its last moves"
build/ygoe-cli selfplay examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --games 2 --iterations 30 --turns 3 --seed 5 --games-out "$OUT/cut_games.jsonl" --out "$OUT/cut_pos.jsonl" > /dev/null 2>&1
python3 - "$OUT/cut_games.jsonl" <<'PY'
import json, sys
g = [json.loads(l) for l in open(sys.argv[1])]
assert g and all(d["fin"] == 1 or (d["last"] and len(d["last"]) <= 30 and "lp" in d and d["why"] == "turns"
                                   and d["secs"] >= 0 and 1 <= len(d["spent"]) <= 3) for d in g), g
print(len(g), "games logged,", sum(d["fin"] == 0 for d in g), "cut")
PY
echo "== self-play from a real end board: the format deck that left it goes first"
build/ygoe-cli selfplay examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --games 1 --iterations 40 --turns 3 --boards examples/end_board_matching.jsonl --board-share 1 --out "$OUT/board_pos.jsonl" > "$OUT/board_sp.txt" 2>&1
grep -q "^1 real end boards to start from" "$OUT/board_sp.txt"
grep -q "^game 1-0: " "$OUT/board_sp.txt"
echo "== training: a move past its limit is cancelled by the watchdog; the game is kept as a replay"
YGOE_MOVE_SECONDS=0.3 build/ygoe-cli learn examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --dir "$OUT/slowmove" --minutes 0.4 --iterations 400 --turns 4 > /dev/null 2>&1
grep -q '"slow_move":true' "$OUT/slowmove/slow_games.jsonl"
python3 -c "
import json,sys
for l in open(sys.argv[1]):
    d=json.loads(l)
    if d.get('replay'):
        json.dump(d['replay'],open(sys.argv[2],'w')); sys.exit(0)
sys.exit('no replay in slow_games.jsonl')" "$OUT/slowmove/slow_games.jsonl" "$OUT/slow_replay.json"
build/ygoe-cli simreplay "$OUT/slow_replay.json" > /dev/null
echo "== imported replays: a YGO Omega-style recording followed into a replay, rebuilt, reviewed"
YGOE_FOLLOW_REPLAY=1 build/ygoe-cli followtest examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --seed 4 --turns 4 | tail -1 > "$OUT/followed.json"
python3 - "$OUT" <<'PY'
import json, sys
out = sys.argv[1]
r = json.loads(open(out + "/followed.json").read())
assert r.get("replay") and r["replay"]["responses"], "the follower gave no replay"
json.dump(r["replay"], open(out + "/followed_replay.json", "w"))
json.dump({"task": "review", "replay": r["replay"], "players": [0], "iterations": 30}, open(out + "/review.json", "w"))
PY
build/ygoe-cli simreplay "$OUT/followed_replay.json" | grep -q "^after"
build/ygoe-cli json analyze "$OUT/review.json" | grep -q '"reviewed":[1-9]'
echo "== simulator replays: a saved duel is rebuilt with the same log, and targets are shown"
build/ygoe-cli duel examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --bot0 easy --bot1 easy --turns 4 --seed 11 --save "$OUT/sim.json" | grep -v "^  >\|bot decisions\|^$" > "$OUT/sim.txt"
build/ygoe-cli simreplay "$OUT/sim.json" | grep -v "^  >\|^after\|  chain:\|  next:\|^$" | diff -q - "$OUT/sim.txt" > /dev/null
grep -q " targets " "$OUT/sim.txt"
echo "== simulator duels for training: start positions and the person's moves judged"
python3 - "$OUT/sim.json" "$OUT/sims.jsonl" <<'PY2'
import json, sys
r = json.load(open(sys.argv[1]))
json.dump({"game": "t1", "human": 0, "setup": r["setup"], "responses": r["responses"]}, open(sys.argv[2], "w"))
PY2
build/ygoe-cli sims "$OUT/sims.jsonl" --starts "$OUT/sims_starts.jsonl" --examples "$OUT/sims_hex.jsonl" --example-seconds 8 > "$OUT/sims.txt"
grep -q '"kind":"start","src":"sim","turn":2,' "$OUT/sims_starts.jsonl"
grep -q '"kind":"hex","game":"sim-t1"' "$OUT/sims_hex.jsonl"
echo "== a person's duel: every card action says where its card is, selections picked card by card"
timeout 900 build/ygoe-cli humanplay examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --seed 8 --turns 6 > "$OUT/humanplay.txt"
grep -q "picked card by card [1-9]" "$OUT/humanplay.txt"
echo "== zones: Elfnote Regina goes to the center; a Pendulum deck keeps its Pendulum Zones free"
# (examples/sim_elfnote_mirror.json: an app bot-vs-bot duel where both went wrong)
build/ygoe-cli simreplay examples/sim_elfnote_mirror.json --at 27 --options | grep -A1 "next: P1 place, minor" | grep -q "Monster Zone, column 3"
build/ygoe-cli simreplay examples/sim_elfnote_mirror.json --at 192 --options | grep -A1 "next: P1 place" | tail -1 | grep -qv "column 1\|column 5"
echo "== battle: on an open field the bot attacks instead of ending the Battle Phase"
build/ygoe-cli simreplay examples/sim_elfnote_mirror.json --at 304 --bot normal --iterations 60 | grep -q "battle: Attack with"
echo "== negates wait for an activation: Infinite Impermanence in an open Battle Phase window"
YGOE_BOT_DEBUG=1 build/ygoe-cli simreplay examples/sim_elfnote_mirror.json --at 848 --bot normal --iterations 60 2> "$OUT/imperm.txt" | grep -q "chain: Don't respond"
grep -q "Infinite Impermanence: no activation to answer" "$OUT/imperm.txt"
echo "== board-dependent values: Angelechy Endgame Problem's tiers, Rhapsodia's Synchro rider and GY target"
build/ygoe-cli profile examples/decks/angelechy_luna_mardelplata_2026-11.ydk | grep "Endgame Problem.*depends on the board" | grep -q "1+ .* 4+ 0.35"
build/ygoe-cli profile examples/decks/elfnote_koller_wien_2026-11.ydk | grep "Rhapsodia.*depends" | grep -q "GY to target"
echo "== Traps from the hand: Dominus cards count as interruptions from the hand"
build/ygoe-cli profile examples/decks/angelechy_luna_mardelplata_2026-11.ydk | grep "Dominus Purge" | grep -q "from hand"
# what each locks when activated from the hand: Attributes for the rest of the Duel, or the hand, GY and banishment
build/ygoe-cli profile examples/decks/angelechy_luna_mardelplata_2026-11.ydk > "$OUT/dominus.txt"
grep "Dominus Impulse" "$OUT/dominus.txt" | grep "from the hand locks" | grep -q "EARTH, WIND, LIGHT"
printf '#main\n58053438\n58053438\n58053438\n#extra\n!side\n' > "$OUT/songs.ydk"
build/ygoe-cli profile "$OUT/songs.ydk" | grep -q "from the hand locks: monsters in the hand, GY, banishment"
echo "== a lethal Kusanagi board: Medicurius banishes it at the start of the Battle Phase"
# (examples/sim_angelechy_vs_elfnote.json: an app duel where the Elfnote bot let it attack)
# (the search runs on several threads, so it isn't fully repeatable: one retry)
medicurius() { build/ygoe-cli simreplay examples/sim_angelechy_vs_elfnote.json --at 138 --bot normal --iterations 300 > "$OUT/medicurius.txt"; grep -q "chain: Chain Medicurius" "$OUT/medicurius.txt"; }
medicurius || medicurius
echo "== a hand trap isn't Normal Summoned for nothing (Mulcharmy Fuwalos, turn 9 of the Elfnote mirror)"
build/ygoe-cli simreplay examples/sim_elfnote_mirror.json --at 512 --bot normal --iterations 300 | grep "idle:" | grep -vq "Normal Summon Mulcharmy Fuwalos"
echo "== turn goal: candidate lines scored by what they are worth when the opponent answers"
YGOE_PLAN_DEBUG=1 build/ygoe-cli simreplay examples/sim_angelechy_vs_elfnote.json --at 104 --bot normal --iterations 100 2> "$OUT/goal.txt" > /dev/null
grep -q "turn goal: the planned turn wins" "$OUT/goal.txt"
echo "== turn planner: no Battle Phase with no monsters while combo cards are left"
build/ygoe-cli simreplay examples/sim_elfnote_mirror.json --at 197 --bot normal --iterations 150 > "$OUT/plan197.txt"
grep "idle:" "$OUT/plan197.txt" | grep -vq "Go to Battle Phase"
echo "== once per turn: the rules core's count of what is left reaches the board"
# (a fixed point of a saved duel: Angelechy Seneschal has used one of its effects this turn)
YGOE_BOT_DEBUG=1 build/ygoe-cli simreplay examples/sim_angelechy_vs_elfnote.json --at 120 --bot normal --iterations 30 \
  > /dev/null 2> "$OUT/opt.txt"
python3 -c "
import re,sys
used=[m for m in re.findall(r'once per turn: (\d+)/(\d+) left', open(sys.argv[1], errors='replace').read()) if int(m[0]) < int(m[1])]
sys.exit(0 if used else 'no card showed a once-per-turn effect used')" "$OUT/opt.txt"
echo "== JSON API"
for call in analyze profile side; do
  build/ygoe-cli json "$call" "examples/request_$call.json" > "$OUT/$call.json"
done

echo "== video lines (one playable line, one that isn't)"
build/ygoe-cli json lines examples/request_lines.json > "$OUT/lines.json"
grep -q '"verified":1,' "$OUT/lines.json"

echo "== benchmark (replay lines, small budget: the checker must still follow them)"
build/ygoe-cli bench bench/suite.json --only lines --iterations 150 --out "$OUT/bench.json" > "$OUT/bench.txt"
python3 -c "import json,sys; t=json.load(open(sys.argv[1]))['totals']; sys.exit(0 if t['lines.followed'] >= 0.85 else 'replay lines followed: %.2f' % t['lines.followed'])" "$OUT/bench.json"
echo "== learning: combo pieces, self-play (best of 3, starts), training, policy, arena (tiny)"
rm -f "$OUT/sp.jsonl" "$OUT/sp.pjsonl" "$OUT/sp.nejsonl" "$OUT/sp.gjsonl"
mkdir -p "$OUT/libs"
rm -f "$OUT/pool.json"
build/ygoe-cli library examples/decks/angelechy_luna_mardelplata_2026-11.ydk --hands 1 --iterations 60 \
  --pool "$OUT/pool.json" --new-out "$OUT/new.json" --out "$OUT/libs/angelechy_luna_mardelplata_2026-11.json" > "$OUT/lib.txt"
# the shared pool: a run's pieces go in, and the next run's library starts from them
build/ygoe-cli pool-merge "$OUT/pool.json" "$OUT/new.json" --out "$OUT/pool.json" | grep -q "shared pool: [1-9]"
# a share of the pool for each format deck: with a cap of 2, the pieces kept are ones the decks can play
build/ygoe-cli pool-merge "$OUT/pool.json" --decks examples/decks --max 2 --out "$OUT/pool_small.json" > "$OUT/pool_small.txt"
# (at most 2: the 60-iteration library finds 1 to 3 pieces, not always 2 the decks can play)
grep -qE "shared pool: [12] pieces" "$OUT/pool_small.txt"
# a line another beats in everything goes (a copy that leaves a card less and is worth less);
# the app's copy holds the best lines of each format deck
# (the 60-iteration library sometimes finds only a piece that ends the turn at once, leaving
# nothing: then there is no line to beat, and this check is skipped)
rm -f "$OUT/worse.json"
python3 -c "
import json,sys
d=json.load(open(sys.argv[1])); P=[x for x in d['pieces'] if x['leaves']]
if P:
    p=P[0]
    q=json.loads(json.dumps(p)); q['leaves']=q['leaves'][1:]; q['value']=p['value']-1; q['best']=p.get('best',p['value'])-1
    json.dump({'lines':1,'pieces':[q]},open(sys.argv[2],'w'))" "$OUT/pool.json" "$OUT/worse.json"
if [ -f "$OUT/worse.json" ]; then
  build/ygoe-cli pool-merge "$OUT/pool.json" "$OUT/worse.json" --decks examples/decks --out "$OUT/pool_q.json" \
    --app-out "$OUT/pool_app.json" > "$OUT/pool_q.txt"
  grep -q "1 beaten in everything by another" "$OUT/pool_q.txt"
  grep -q "the app's copy: [1-9]" "$OUT/pool_q.txt"
  # the next run's library starts from the shared pool's pieces
  build/ygoe-cli library examples/decks/angelechy_luna_mardelplata_2026-11.ydk --hands 1 --iterations 60 --seed 2 \
    --pool "$OUT/pool.json" --out "$OUT/lib2.json" | grep -q "and [1-9][0-9]* the shared pool has"
else
  echo "   (no piece leaving cards this time: the beaten-line and pool-start checks skipped)"
fi
YGOE_FOLLOW_JSONL=1 build/ygoe-cli followtest examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --seed 1 --turns 4 > "$OUT/follow.json"
python3 -c "import json,sys; [print(l) for r in map(json.loads, open(sys.argv[1])) for l in r['jsonl'].splitlines() if '\"kind\":\"start\"' in l]" "$OUT/follow.json" > "$OUT/starts.jsonl"
# the upload holds every position the follower counted (and the follower version the app checks)
python3 -c "
import json,sys
r=json.loads(open(sys.argv[1]).readline())
n=sum(1 for l in r['jsonl'].splitlines() if '\"f\":' in l)
sys.exit(0 if r['positions'] > 0 and n == r['positions'] and r.get('follow_version', 0) >= 2 else f'positions: {n} written, {r[\"positions\"]} counted')" "$OUT/follow.json"
build/ygoe-cli selfplay examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --games 2 --iterations 40 --turns 3 --net none --libraries "$OUT/libs" --bo3 1 --explore 0.5 \
  --starts "$OUT/starts.jsonl" --start-share 0.5 --policy-out "$OUT/sp.pjsonl" --out "$OUT/sp.jsonl" \
  --ne-explore 0.2 --ne-out "$OUT/sp.nejsonl" --games-out "$OUT/sp.gjsonl" > "$OUT/sp.txt"
python3 tools/ml/nonengine.py values "$OUT/sp.gjsonl" --out "$OUT/ne_values.json" > /dev/null
# few real start positions: a share scaled down (50 for the full share), so one isn't played over and over
n=$(grep -c '"kind":"start"' "$OUT/starts.jsonl" || true)
grep -qE "^$n real start positions: [0-9.]+% of the games start there" "$OUT/sp.txt"
# the pipeline following the app's uploaded games (a real 2-turn YGO Omega game, followed to the end)
build/ygoe-cli followall examples/follow_input.jsonl --out "$OUT/fa.jsonl" --summary "$OUT/fa_sum.jsonl" > /dev/null
# the follow cache: a game followed with the same upload and follower comes from it, unchanged
rm -rf "$OUT/fc1" "$OUT/fc2"
python3 tools/ml/follow_cache.py split examples/follow_input.jsonl "$OUT/none.gz" K "$OUT/fc_todo.jsonl" "$OUT/fc1" 1 > /dev/null
build/ygoe-cli followall "$OUT/fc_todo.jsonl" --out "$OUT/fc1/pos-1.jsonl" --summary "$OUT/fc1/sum-1.jsonl" > /dev/null
python3 tools/ml/follow_cache.py update "$OUT/fc1" "$OUT/fc.jsonl.gz" > /dev/null
python3 tools/ml/follow_cache.py split examples/follow_input.jsonl "$OUT/fc.jsonl.gz" K "$OUT/fc_todo2.jsonl" "$OUT/fc2" 1 | grep -q "1 games from earlier runs, 0 to follow"
cmp <(cat "$OUT"/fc1/pos-1.jsonl "$OUT"/fc1/sum-1.jsonl | sort) <(sort "$OUT/fc2/cache-pos.jsonl")
python3 tools/ml/follow_cache.py split examples/follow_input.jsonl "$OUT/fc.jsonl.gz" K2 "$OUT/fc_todo3.jsonl" "$OUT/fc3" 1 | grep -q "0 games from earlier runs, 1 to follow"
python3 -c "
import json,sys
s=json.loads(open(sys.argv[1]).readline()); n=sum(1 for l in open(sys.argv[2]) if '\"f\":' in l)
sys.exit(0 if s['complete'] and n > 0 else f'followall: complete {s[\"complete\"]}, {n} positions')" "$OUT/fa_sum.jsonl" "$OUT/fa.jsonl"
# an opponent Setting a Spell/Trap nobody saw (their Deck unknown): a Trap stand-in is Set there
# (a monster stand-in stopped the game at the Set), and the game is followed to its end
build/ygoe-cli json follow examples/follow_set_hidden.json | python3 -c "
import json,sys
d=json.loads(sys.stdin.read()); sys.exit(0 if d['complete'] else f'follow (hidden Set): stopped, {d[\"stopped\"]}')"
mkdir -p "$OUT/followed" && cp "$OUT/fa.jsonl" "$OUT/fa_sum.jsonl" "$OUT/followed/"
python3 tools/ml/replays.py merge "$OUT/none.jsonl" "$OUT/followed" "$OUT/merged.jsonl" > /dev/null
python3 tools/ml/decklib.py decks --starts "$OUT/starts.jsonl" --out "$OUT/deck_library.json" > /dev/null
# going-second combo lines: the deck against a real end board (a turn 2 start), its pieces marked
build/ygoe-cli library examples/decks/angelechy_luna_mardelplata_2026-11.ydk --hands 3 --iterations 60 \
  --boards "$OUT/starts.jsonl" --second-share 1 --out "$OUT/lib_second.json" > "$OUT/lib_second.txt"
grep -q "real end boards to go second against" "$OUT/lib_second.txt"
grep -q '"second":true' "$OUT/lib_second.json"
# a followed game's end board ("kind":"board": the cards nobody saw left out) is one to go second against
build/ygoe-cli library examples/decks/angelechy_luna_mardelplata_2026-11.ydk --hands 1 --iterations 40 \
  --boards examples/end_board.jsonl --second-share 1 --out "$OUT/lib_board.json" > "$OUT/lib_board.txt"
grep -q "^1 real end boards to go second against" "$OUT/lib_board.txt"
python3 tools/ml/end_boards.py --out "$OUT/end_boards.jsonl" examples/end_board.jsonl "$OUT/starts.jsonl" | grep -q "real end boards"
# the puzzle: the turn planner plays the library's pieces put in different orders before improving the line
YGOE_PLAN_DEBUG=1 build/ygoe-cli simreplay examples/sim_angelechy_vs_elfnote.json --at 104 --bot normal --iterations 100 \
  --lib "$OUT/lib_second.json" 2> "$OUT/puzzle.txt" > /dev/null
grep -q "arrangements of combo pieces played" "$OUT/puzzle.txt"
grep -q "deck plan: .* going-second pieces" "$OUT/puzzle.txt"
# a grind deck (going-second lines that break the board, none that won): the same library with no wins
python3 -c "
import json,sys
d=json.load(open(sys.argv[1]))
for p in d:
    p['value']=min(p.get('value',0),0.8); p.pop('best',None)
json.dump(d,open(sys.argv[2],'w'))" "$OUT/lib_second.json" "$OUT/lib_grind.json"
YGOE_PLAN_DEBUG=1 build/ygoe-cli simreplay examples/sim_angelechy_vs_elfnote.json --at 104 --bot normal --iterations 60 \
  --lib "$OUT/lib_grind.json" 2> "$OUT/grind.txt" > /dev/null
grep -q "(a grind deck)" "$OUT/grind.txt"
# hidden information: every guess of the other player's cards keeps what the bot sees (guessed decks from data/)
YGOE_HIDDEN_DEBUG=1 build/ygoe-cli selfplay examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --games 1 --iterations 30 --turns 3 --net none --seed 4 --out "$OUT/hidden.jsonl" > /dev/null 2> "$OUT/hidden.txt"
grep -q "hidden: turn 2" "$OUT/hidden.txt" && ! grep -v " 0 bad" "$OUT/hidden.txt" | grep -q "^hidden" || { echo "hidden information failed"; exit 1; }
build/ygoe-cli nonengine examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk | grep -q "hand trap"
# a card naming a card of the archetype is engine (12 Dec: Comic Cat names "Toon World"), not non-engine
build/ygoe-cli nonengine examples/decks/toon_gebhardt_2026-12.ydk > "$OUT/toon_ne.txt"
grep -q "Effect Veiler" "$OUT/toon_ne.txt"
! grep -q "Comic Cat" "$OUT/toon_ne.txt"
python3 tools/ml/train.py "$OUT/sp.jsonl" "$OUT/starts.jsonl" --epochs 2 --out "$OUT/net.json" --report "$OUT/net_report.json" > /dev/null
# card weights (B1): self-play positions carry their cards; the engine computes the same
# correction as train.py (weights kept even without enough data, for the check)
grep -q '"c":\[[0-9]' "$OUT/sp.jsonl"
python3 tools/ml/train.py "$OUT/sp.jsonl" --epochs 2 --card-prior 5 --force-cards --out "$OUT/net_cards.json" > /dev/null
build/ygoe-cli netcheck "$OUT/net_cards.json" "$OUT/sp.jsonl" > "$OUT/netcheck_cards.txt"
python3 - "$OUT/net_cards.json" "$OUT/sp.jsonl" "$OUT/netcheck_cards.txt" <<'PY'
import json, sys
import numpy as np
sys.path.insert(0, "tools/ml")
import train as T
n = json.load(open(sys.argv[1]))
assert n.get("cards"), "no card weights"
net = T.Net([n["layers"][0]["in"]] + [l["out"] for l in n["layers"]], np.random.default_rng(0))
for i, l in enumerate(n["layers"]):
    net.W[i] = np.array(l["w"]).reshape(l["out"], l["in"]); net.b[i] = np.array(l["b"])
net.scale = n["scale"]
w = {int(i): v for i, v in n["cards"]}
cpp = [float(x) for x in open(sys.argv[3])]
for k, line in enumerate(open(sys.argv[2])):
    d = json.loads(line)
    x = (np.array([d["f"]]) - np.array(n["mean"])) / np.array(n["std"])
    c = net.correction(x)[0] + net.scale * sum(w.get(i % T.CARD_DIM, 0) for i in d["c"])
    assert abs(c - cpp[k]) < 2e-3, (k, c, cpp[k])
PY
build/ygoe-cli policy-train "$OUT/sp.pjsonl" --epochs 1 --out "$OUT/policy.json" --report "$OUT/policy_report.json" > /dev/null
build/ygoe-cli arena examples/decks/angelechy_luna_mardelplata_2026-11.ydk examples/decks/elfnote_koller_wien_2026-11.ydk \
  --games 2 --iterations 40 --turns 2 --net "$OUT/net.json" --vs none --policy "$OUT/policy.json" --vs-policy none \
  --libraries "$OUT/libs" --out "$OUT/arena.json" > "$OUT/arena.txt"
python3 -c "import json,sys; r=json.load(open(sys.argv[1])); sys.exit(0 if r['games']==2 and len(r['pairs'])==1 else 'arena failed')" "$OUT/arena.json"
mkdir -p "$OUT/arena"
cp "$OUT/arena.json" "$OUT/arena/arena-1.json"
python3 tools/ml/arena.py "$OUT/arena" --pending "$OUT/none.json" --out-pending "$OUT/pending.json" --run 1 > /dev/null
python3 -c "import json,sys; v=json.load(open(sys.argv[1])); sys.exit(0 if 'first' in v else 'no first/second rates')" "$OUT/ne_values.json"
echo "== asset pack + JNI"
python3 tools/make_pack.py third_party/CardScripts data "$OUT/pack" > /dev/null
mkdir -p "$OUT/classes"
javac -d "$OUT/classes" tests/jni/com/ygoengine/*.java
java -Djava.library.path=build-jni -cp "$OUT/classes" com.ygoengine.JniSmoke "$OUT/pack" examples | grep -v '^progress'
echo "all desktop checks passed"
