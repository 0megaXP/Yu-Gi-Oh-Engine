# Learn run issues (archive, up to 2 Dec 2026)

**From 3 Dec the Learn runs' problems are tracked as GitHub issues** with the `learn-run` label
(https://github.com/0megaXP/Yu-Gi-Oh-Engine/issues?q=label%3Alearn-run): one issue per problem, a
comment for each run it happens in again, closed by the commit that fixes it ("Fixes #N") and
reopened if it comes back. The run report sends each run's full numbers as its message. This file
is no longer updated; it keeps the history of the runs from 27 Nov to 2 Dec.

What went wrong, or looked wrong, in the Learn runs (`.github/workflows/ml.yml`), newest run first.
The run report added a section here for every run it reported.

Status: **open** (not dealt with), **watch** (expected, or to check again on the next runs),
**fixed** (with the commit), **by design** (how it is meant to work).

**Fixed on 30 Nov (411f51e)**, for the runs from 1 Dec on: the stuck games (the rules core's script
budget counts time now: the stuck moves of 29-30 Nov end in 3-14 s), one start position replayed
over and over (the share scales with how many there are), the schedule (an hourly gate instead of
fixed slots), and the follow cache re-following every game after a kept value network.

**Fixed on 1 Dec**: the schedule, again (the hourly cron never fired after 411f51e): each run now
starts the next one as it ends, waiting until 5 h 45 min after its start; the hourly cron is a backup.

---

## night-46864517347 — 2 Dec, 11:46–17:13 (Rome), started by the previous run

Built def436d (learned night-46817669312; includes 1eb6661 judge each game in a child process, 1b994cb rules core
patch 0006, c8f86b7 real players' moves weighted like the searches). Success; kept 479264e (non-engine values, end
boards, evaluator settings rejected; no part won the arena); publish ran (46923396099); `next` started
night-46923435788 at once (it builds 479264e, with 5dcc97a's turn-limit logging).

- **noted — the followall segmentation faults are gone** (open since 1 Dec 19:57): all 24 follow shards finished,
  "0 games crashed while judging" in every one (13 of 24 crashed last run). 1eb6661/1b994cb did it.
- **noted — real players' moves judged are back to full**: 111,620 judged, 61,137 examples (average weight
  0.84–0.87) in 24 shards (3,232 / 1,683 in 6 shards last run); 61,169 real players' moves as policy examples in
  training (40,473). Human log loss 0.934 → 0.561.
- **watch — follow re-followed every game** (0 of 5,699 from the cache, 107 min; 53.5 last run): the cache key
  hashes engine/src, changed by 1b994cb. All 5,699 games followed (2,966), 74,444 positions (41,160 + 19,354 from
  the app), 794 to the end (379), 33.4% of moves followed (32.7%); stops mostly in turns 1–2 ("the game went
  differently" 3,055, "too many tries" 1,418). Beside self-play, so the run wasn't longer; 5dcc97a changes
  engine/src again, so the next run will likely miss the cache too.
- **noted — the self-play policy log loss barely moved**: 1.083 → 1.086 (+0.003; +0.013 last run), within the
  0.01 c8f86b7 allows; overall 1.058 → 0.998. The new policy went to the arena: 0.518 ± 0.053 after 1 run.
- **by design — arena**: evaluator settings `hand_trap_prior` 5 rejected, 0.490 ± 0.025 after 4 runs (120 pairs;
  0.567 tonight on 20 pairs), remembered in data/eval_params.rejected.json; non-engine timing rejected, 0.489 ±
  0.022 after 4 runs (160 pairs; 0.501 tonight). New and pending after 1 run (40 pairs each): value network 0.514
  ± 0.039, at half strength 0.544 ± 0.041, move policy 0.518 ± 0.053. Arena 105 min (95).
- **noted — 7.6% of games cut at the turn limit** (68 of 895; 9.9% last run), down after three runs up:
  Tri-Brigade 12.0% (16.5%), Unchained 12.0% (11.8%), Toon 11.3% (16.5%), Ryzeal 8.6% (11.4%), Elfnote 7.8%
  (8.4%). Built before 5dcc97a, so no "where the games stood" lines yet.
- **watch — going second never won for three decks, second run in a row**: Toon 0 of 57 going-second pieces in a
  line that won (0 of 63), Tri-Brigade Toon 0 of 66 (0 of 66), Unchained 0 of 45 (0 of 45); Radiant Typhoon 9 of
  45 (11 of 58); Ryzeal Toon better, 25 of 59 (9 of 65).
- **noted — no new real end boards**: 1,919 (+0; +1 last run). data/end_boards.jsonl was still committed,
  rewritten from tonight's re-follow under the new engine.
- **watch — `local-slow-*` uploads up**: 22 during the run (12 last run), 82 games (34), all `timed_out` after
  112–243 moves in turns 2–11; none stuck or slow; 0 `ci-stuck-*`. The app's deck learning seems to be running
  around the clock (one upload every 15 min).
- **watch — ml-data growing**: 171 assets at build, 245 now (180 last run). `local-slow-*` (46) and `ci-stuck-*`
  (33) are never packed or pruned; at ~22 `local-slow-*` a run that is roughly 100 a day toward the 1,000 limit.
- **noted — format decks**: the same eight as last run. Shared pool 28,232 pieces (964 found this run, 78
  beaten); the app's copy 8,874 (8,745). 65 `local-pos-*`/`local-pol-*` uploads used (1,182 games, 47,442
  positions, 25,957 policy examples; 25 uploads last run) and 2 simulator starts (32 moves). Value network
  learned card values again (`card_weights` 49,431; 40,143), validation 0.548 (0.547), layers only 0.554.
- **watch — the hourly backup never fired during the run**: no `schedule` run in its 5 h 27 min (one last run).
  The chain works (next run dispatched 3 s before this one ended).
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46817669312 — 2 Dec, 06:30–11:46 (Rome), started by the previous run

Built 9776479 (learned night-46776659684; no engine change). Success; kept def436d (non-engine values, end
boards, deck library; no part won the arena); publish ran (46864492688); `next` started night-46864517347 at
once (it builds 1eb6661/1b994cb/c8f86b7, pushed during this run).

- **open — followall crashed with a segmentation fault again**, as on 2 Dec 01:11, a little worse: 13 of the
  24 follow shards (11 last run). Only 6 shards wrote their summaries; 1eb6661 (judge each game in a child
  process) and 1b994cb (rules core patch 0006) were pushed during this run and apply from night-46864517347.
- **noted — the follow cache worked**: 2,909 of 5,699 games from the cache, 2,790 to follow; follow took 53.5
  min (94.5 last run). 2,966 games followed (2,795), 41,160 positions (38,580), 379 to the end, 32.7% of moves
  followed; the other 2,733 fell back to the app's 19,354 positions. Stops mostly in turns 1–2 ("the game went
  differently" 1,657, "too many tries" 780). Cache now 3,196 games.
- **watch — few real players' moves judged tonight**: 3,232 judged, 1,683 examples (average weight 0.84–0.87)
  in the 6 shards that finished (27,449 / 14,620 last run), because of the crashes; one finished shard judged 0.
  Training still had 40,473 real players' moves as policy examples (37,100). Human log loss 0.935 → 0.561.
- **watch — the self-play policy log loss got worse again**: 1.081 → 1.094 (last run 1.077 → 1.089), while the
  human one fell; overall 1.048 → 0.974. c8f86b7 (real players' moves weighted like the searches) is meant
  to address this from the next run.
- **noted — the value network learned card values** (`card_weights` 40,143; 0 the last two runs): validation
  log loss 0.547 with them, 0.554 with the layers only (0.550 last run), base 0.665. It didn't go to the
  arena: check.py sent nothing new while the four older parts were pending.
- **by design — arena**: value network (from night-46661593900) rejected, 0.490 ± 0.017 after 4 runs (220
  pairs; 0.452 tonight); at half strength rejected, 0.506 ± 0.022 (160 pairs; 0.468 tonight) — close but not
  enough after 4 runs. Pending: non-engine timing 0.486 ± 0.026 (120 pairs; 0.482 tonight), evaluator
  settings `hand_trap_prior` 5 0.474 ± 0.028 (100 pairs; 0.412 tonight, falling). Arena 95 min (100).
- **watch — 9.9% of games cut at the turn limit** (89 of 898; 7.3% last run), just under the 10% mark and
  getting worse for the third run: Tri-Brigade 16.5% (9.4%), Toon 16.5% (11.7%), Unchained 11.8% (9.1%),
  Ryzeal 11.4% (10.3%), Elfnote 8.4%. 31 fewer games (898); 41,172 positions (42,302: 39,068 normal, 1,986 from
  real end boards, 118 from real start positions).
- **watch — going second never won for three decks**: Toon 0 of 63 going-second pieces in a line that won (2 of
  53), Tri-Brigade Toon 0 of 66 (2 of 67), Unchained 0 of 45 (4 of 44), Ryzeal Toon 9 of 65 (20 of 57); Radiant
  Typhoon 11 of 58 (10 of 43). The Ars Magna decks and Angelechy are fine (29–47 each).
- **noted — format decks**: the same eight as last run. Shared pool 27,475 pieces (970 found this run, 51
  beaten); the app's copy 8,745 (8,611). 1,919 real end boards (+1), committed. ml-data 135 assets at build,
  180 now.
- **noted — the app's deck learning**: 25 `local-pos-*`/`local-pol-*` uploads used (920 games, 37,932
  positions, 17,413 policy examples) and 2 simulator starts (32 moves). 12 `local-slow-*` uploads during the
  run (34 games, all `timed_out` after 118–253 moves in turns 2–9; none stuck or slow; 6 games last run);
  0 `ci-stuck-*`.
- **watch — the hourly backup fired once**: a `schedule` run at 07:54 (gate only, rightly skipped), the first
  since 30 Nov, but only one in this run's 5 hours. The chain works (next run 0 s after this one ended).
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46776659684 — 2 Dec, 01:11–06:30 (Rome), started by the previous run

Built ffe7618 (learned night-46720697329; includes 91b7f0c/072530d: parallel games, simulator duels, live
duel). Success; kept 9776479 (non-engine values, the format's decks, end boards, deck library; no part won
the arena); publish ran (46817650159); `next` started night-46817669312 at once.

- **open — followall crashed with a segmentation fault again**, as on 1 Dec 19:57, no better: 11 of the 24
  follow shards (2 in five of the six jobs, 1 in the other). 2,795 of 5,699 games followed (38,580
  positions), the other 2,904 fell back to the app's 20,110 positions; only 5 shards wrote their real
  players' moves.
- **watch — follow re-followed every game again** (0 of 5,699 from the cache, 94.5 min; 96 last run): the
  cache key hashes engine/src, changed again by 91b7f0c/072530d. The cache now holds 3,021 games and the next
  run builds no engine change, so it should be used there. Beside self-play, so the run wasn't longer.
- **noted — real players' moves judged**: 27,449 judged, 14,620 examples (average weight 0.85–0.87) in the 5
  shards that finished (32,331 / 17,021 last run); 37,100 real players' moves as policy examples in
  training (35,576). Human log loss 0.936 → 0.573.
- **watch — the self-play policy log loss got worse** with the new policy: 1.077 → 1.089 (last run 1.111 →
  1.083), while the human one fell 0.936 → 0.573: the real players' moves may be pulling the policy away
  from the bots' searches. Overall 1.047 → 0.979.
- **watch — no new part went to the arena**: check.py sent nothing new; the four pending parts filled it.
  Value network 0.505 ± 0.020 after 3 runs (160 pairs; 0.530 tonight), at half strength 0.519 ± 0.026 (120
  pairs; 0.480 tonight), non-engine timing 0.487 ± 0.032 (80 pairs; 0.473 tonight), evaluator settings
  `hand_trap_prior` 5 0.516 ± 0.038 (60 pairs; 0.501 tonight). All pending; the full value network is
  sitting at 0.50 and keeps tonight's network out of the arena. Arena 100 min (93).
- **watch — the value network learned no card values again** (`card_weights` 0), as on 1 Dec 19:57;
  validation log loss 0.550 (0.549 last run), base 0.664.
- **watch — 7.3% of games cut at the turn limit** (68 of 929; 6.3% last run): Toon 11.7% (7.6%), Ryzeal
  10.3% (5.7%), Tri-Brigade 9.4% (8.1%), Unchained 9.1% (9.2%), Radiant 6.1%. Worse again, back to the
  level before the 1 Dec fix; 68 fewer games (929).
- **watch — going second rarely wins, Toon worse**: Toon 2 of 53 going-second pieces in a line that won (9
  of 62), Tri-Brigade Toon 2 of 67 (2 of 58), Unchained 4 of 44 (6 of 43), Radiant Typhoon 10 of 43 (14 of
  48); Ryzeal Toon better, 20 of 57 (11 of 65).
- **noted — format decks**: five lists moved from their 17 Nov to their 18 Nov version (same players:
  Angelechy bricard, Ars Magna Power Patron Artmage dumoulin, Radiant Typhoon gangapersaud, Ryzeal Toon
  roberts, Tri-Brigade Toon damadzic; 91–97% the same). Shared pool 26,715 pieces (967 found this run, 64
  beaten); the app's copy 8,611 (8,499). 1,918 real end boards (+7), committed.
- **noted — the app's deck learning**: 5 `local-pos-*`/`local-pol-*` uploads used (846 games, 35,166
  positions, 15,097 policy examples) and 2 simulator starts (32 moves). 2 `local-slow-*` uploads since the
  last run ended (6 games, all `timed_out` after 157–187 moves in turns 2–6; none stuck or slow); 0 `ci-stuck-*`.
- **open — the hourly backup still never fires**, as on 1 Dec: no `schedule` run since 30 Nov. The chain
  works (the next run started 2 s after this one ended).
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46720697329 — 1 Dec, 19:57–01:11 (Rome), started by the previous run

Built 2670269 (learned night-46661593900; includes 1783c8c/3c6e518: card values, real players' moves as
policy examples). Success; kept ffe7618 (move policy 0.649, non-engine values, the format's decks, end
boards, deck library); publish ran (46776626876); `next` started night-46776659684.

- **open — followall crashed with a segmentation fault** in at least 11 of the 24 follow shards (the
  new `--examples` path, engine/src/human.cpp; 0 crashes the run before without it): only 2,764 of 5,676
  games followed (37,852 positions; 74,112 last run), the other 2,912 fell back to the app's 18,960
  positions, and the follow cache shrank to 2,956 games, so the next run re-follows the rest.
- **open — follow took 96 min** (61–96 min per job; 66 last run, 0.4 the run before): 0 of 5,676 games
  from the cache again (the cache key hashes engine/src, changed by 1783c8c) and every move judged within a
  5,400 s budget. It runs beside self-play, so the run wasn't longer, but the cache can't help until
  the follower stops changing.
- **noted — real players' moves judged**: 32,331 judged, 17,021 examples (average weight 0.85–0.87) in the 6
  shards that finished; 35,576 real players' moves as policy examples in training (partial shards
  included). Human log loss 0.969 → 0.567 with the new policy; it goes to the arena next run at the earliest.
- **by design — arena**: move policy (from night-46661593900) kept, 0.592 ± 0.030 (2 runs, 80 pairs; 0.649
  tonight). Pending: value network at half strength 0.538 ± 0.033 (80 pairs), value network 0.490 ± 0.027
  (100 pairs), new non-engine timing 0.502 ± 0.048 (40 pairs), evaluator settings `hand_trap_prior` 5
  0.548 ± 0.067 (20 pairs). Arena 93 min (81): five parts instead of four.
- **watch — the value network learned no card values** (`card_weights` 0): the card weights didn't beat the
  layers on held-out games; only tonight's positions carry the cards (`"c"`), which also doubled the
  night file (2.3 MB, 1.0 MB last run).
- **watch — 6.3% of games cut at the turn limit** (63 of 997; 8.5% last run): Unchained 9.2%, Tri-Brigade
  8.1%, Toon 7.6% (13.9%), Elfnote 6.8%, Ryzeal 5.7% (13.9%). Better, but one run.
- **watch — going second still rarely wins**, better than last run: Tri-Brigade Toon 2 of 58 going-second
  pieces in a line that won (0 of 64), Unchained 6 of 43 (0 of 41), Toon 9 of 62 (0 of 62), Ryzeal Toon 11
  of 65 (15 of 62), Radiant Typhoon 14 of 48 (5 of 47).
- **watch — the app's deck learning is back**: 5 `local-pos-*` (1,966 positions) and 5 `local-slow-*`
  uploads from 00:28 Rome, after this run's train job (they count for the next run). All 22 slow games
  are `timed_out` (none stuck or with a slow move), cut in turns 2–9 after 99–239 moves; 16 of them
  before this run ended.
- **open — the hourly backup still never fires**, as on 1 Dec: no `schedule` run since 30 Nov. The chain
  works (this run started 2 s after the previous one ended), so it only matters if a run fails.
- **noted — format decks**: Ars Magna Elfnote davies (24 Nov) → jimenez (28 Nov); the rest unchanged. Shared
  pool 25,975 pieces (954 found this run, 66 beaten); the app's copy 8,499. 1,911 real end boards (no new).
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46661593900 — 1 Dec, 14:55–19:57 (Rome), started by hand

Added afterwards from the run's logs.

Built 87183b8 (chained runs start at once). Success; kept 2670269 (non-engine values, end boards, deck
library); publish ran (46720671573); `next` started night-46720697329 at once.

- **watch — 8.5% of games cut at the turn limit** (81 of 949; 7.1% on 1 Dec 09:36), the first run with the
  1 Dec hand-trap/tribute fix (c3835f9, 8488a7d): Ryzeal 13.9% (10.5%), Toon 13.9% (9.7%), Unchained 12.9%
  (12.2%), Tri-Brigade 11.3% (11.4%), Elfnote 6.8%. The fix didn't bring it down; 45 fewer games (949).
- **watch — follow re-followed every game** (0 of 5,676 from the cache, 66 min; 0.4 min last run): the
  cache key hashes engine/src, changed by c3835f9/8488a7d. 74,112 positions, 33.4% of moves followed, 792
  games to the end; beside self-play, so no longer run.
- **watch — going second rarely wins**, worse, as on 1 Dec 09:36: Tri-Brigade Toon 0 of 64 going-second pieces
  in a line that won (2 of 56), Unchained 0 of 41 (5 of 46), Toon 0 of 62 (6 of 51), Radiant Typhoon 5 of 47
  (8 of 42), Ryzeal Toon 15 of 62 (18 of 56).
- **by design — arena**: non-engine timing (from 30 Nov) rejected after 4 runs, 0.497 ± 0.019 (160 pairs;
  0.487 tonight). New ones pending: value network at half strength 0.550 ± 0.055 (40 pairs), move policy
  0.535 ± 0.047 (40 pairs), value network 0.497 ± 0.033 (60 pairs).
- **noted — new games from the app**: 5,676 games (5,661) and 1,911 real end boards (1,906), from the
  `inputs-*` upload of 12:07 Rome; still no `local-pos-*`.
- **watch — the start position**: still 1 real start position; 52 of 43,024 positions from it, 2,610 from end
  boards (142 and 1,594 last run).
- **noted — 0 `ci-stuck-*` and 0 `local-slow-*`** since the previous run; arena 81 min (80).
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46646901531 — 1 Dec, 13:31–14:55 (Rome), started by hand

Built 8488a7d (hand traps with ATK). Cancelled in the gate; nothing built, nothing kept, no `next` job.

- **noted — cancelled while waiting in the gate**: started by hand as a chained run while
  night-46608521640 was still in arena; its gate waited 111 min (the old "5 h 45 min after the previous
  start" wait) and was cancelled after 84 min, when 87183b8 (chained runs start at once) was pushed
  and night-46661593900 started by hand. No build, so it cost only a runner sleeping.
- **watch — the gate counted "other runs going: 0"** while night-46608521640 was running, because it was
  dispatched with that run as its `after` (the parent is left out of the count). Right for a run started
  by `next`, but a hand start with `after` set to a run still in self-play would overlap it.

## night-46608521640 — 1 Dec, 09:36–14:37 (Rome), started by hand

Built 0b9aca1 (run issues of night-46539215782). Success; kept 7739f77 (value network at half strength
0.555, non-engine values, the format's decks, end boards, deck library); publish ran (46658213983).

- **open — the hourly backup still never fires**, as on 30 Nov and 1 Dec 00:44: not one `schedule` run since
  30 Nov 09:45 Rome, though the `17 * * * *` cron has been in ml.yml since 411f51e. This run started 3 h 55
  min after the previous one ended (by hand). The new `next` job (c429e2b) was not in this run's commit,
  so the chain starts with night-46661593900 (also by hand, 18 min after this run ended).
- **fixed (411f51e) — the follow cache**: all 5,661 games taken from it, 0 to follow; follow 0.4 min (65 min on
  1 Dec 00:44). Same 73,942 positions, 33.3% of moves followed, 789 games to the end.
- **watch — 7.1% of games cut at the turn limit** (71 of 994; 70 of 990 last run). Unchained 12.2% (8.4%),
  Tri-Brigade 11.4% (10.0%), Ryzeal 10.5% (9.2%), Toon 9.7% (12.3%), Elfnote 7.3%. Built before the 1 Dec
  hand-trap/tribute fix (c3835f9, 8488a7d): the next run is the first to show its effect.
- **watch — going second rarely wins**, as on 1 Dec 00:44: Tri-Brigade Toon 2 of 56 going-second pieces in a
  line that won (5 of 57), Unchained 5 of 46 (1 of 42), Toon 6 of 51 (0 of 59), Radiant Typhoon 8 of 42 (16 of
  46: worse), Ryzeal Toon 18 of 56 (10 of 56).
- **watch — no new games from the app**, as on 30 Nov and 1 Dec 00:44: still 5,661 followed games and 1,906
  real end boards, no new `local-pos-*` (the app uploaded `inputs-*`, `app-pieces.json`, `app-policy.json`
  at 12:07–12:13 Rome).
- **by design — arena**: value network at half strength kept, 0.545 ± 0.023 (3 runs, 120 pairs; 0.555
  tonight); the full-strength value network (0.505 ± 0.021, 180 pairs) stops being tested with it. Move policy
  rejected after 4 runs: 0.510 ± 0.024 (160 pairs; 0.464 tonight, down from 0.526). Non-engine timing still
  pending, 0.501 ± 0.023 (3 runs, 120 pairs).
- **fixed (411f51e) — stuck games**: 0 `ci-stuck-*` and 0 `local-slow-*` since the previous run; arena 80 min
  (77).
- **noted — format decks unchanged** (same 8 archetypes; the files' dates moved a day, with small list
  changes). Shared pool 24,449 pieces (23,687), 939 found this run; the app's copy 8,200 (7,987).
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46539215782 — 1 Dec, 00:44–05:41 (Rome), started by hand

Built 411f51e (the fixes of the open run issues). Success; kept c54c12e (non-engine values, the
format's decks, end boards, deck library); publish ran.

- **open — the schedule, again**, as on 30 Nov, though marked fixed in 411f51e: this run started
  14 h 58 min after the previous one (by hand); the 13:29 and 19:29 slots of 30 Nov never ran, and
  since the hourly gate was pushed (00:01) not one hourly check has started (01:17–06:17 Rome: 0
  Learn runs from the schedule). If the hourly cron doesn't fire, the next run (due from 06:29)
  won't start on its own.
- **fixed (411f51e) — stuck games**: 0 `ci-stuck-*` in self-play and arena (6 on 30 Nov, 9 on 29 Nov).
  The time-based script budget works; arena 77 min (85 on 30 Nov).
- **fixed (411f51e) — one start position replayed over and over**: 44 of 44,220 positions (0.1%)
  from the one real start position (4,150 of 43,196, 10%, on 30 Nov).
- **watch — follow re-followed every game** (65 min, 0 of 5,661 from the cache): expected once,
  because 411f51e changed the cache key and the rules core patch. It ran beside self-play, so it
  didn't make the run longer; the next run should take them all from the cache.
- **watch — going second rarely wins**, as on 30 Nov: Toon (now toon_bittencourt) 0 of 59 going-second
  pieces in a line that won, Unchained (now unchained_dupre) 1 of 42, Tri-Brigade Toon 5 of 57,
  Ryzeal Toon (new in the format) 10 of 56; Radiant Typhoon better, 16 of 46 (3 of 54).
- **watch — no new games from the app** since 29 Nov, as on 30 Nov: still 5,661, no new `local-pos-*`.
- **noted — format decks changed**: Unchained d-angelo → dupre, Toon diaz → bittencourt, Ryzeal Toon
  in, Ars Magna Power Patron Light and Darkness Ritual out. The app's copy of the pool 7,987 pieces
  (8,217).
- **by design — arena**: everything pending. Value network at half strength 0.540 ± 0.028 (2 runs,
  80 pairs; 0.585 tonight), move policy 0.526 ± 0.029 (3 runs), value network 0.495 ± 0.024 (2 runs),
  non-engine timing 0.479 ± 0.028 (2 runs).
- **noted — the issues log's header names the fixes' commit 73bee32**, which doesn't exist: the
  fixes are in 411f51e.
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46384500258 — 30 Nov, 09:45–14:52 (Rome), scheduled (the 07:29 slot)

Built 309719f. Success; kept 5a89548 (non-engine values, the format's decks, deck library).
Added afterwards from the run's logs (the reports didn't run: the week's usage limit was reached).

- **open — 6 stuck games** (selfplay3 ×2, selfplay6, selfplay8, arena5, arena6), as on 29 Nov (7
  and 9): up from 1–2 a run before Toon (toon_diaz) joined Tri-Brigade Toon in the format on 29 Nov.
  Most likely Toon Black Luster Soldier's expensive summon check hitting the script budget in every
  imagined game, so a move runs past the watchdog; stuck arena processes lose their games.
- **open — one start position replayed over and over**, as on 28 Nov: 4,150 of 43,196 positions
  (10%) from the only real start position.
- **open — the schedule**: started 2 h 16 min late; the 01:29 and 13:29 slots came during runs and
  never ran, and the 19:29 slot hadn't started by 23:30. Two runs a day instead of four.
- **watch — going second never wins for two decks**: Unchained 0 of 45 going-second lines won,
  Toon 0 of 58, Tri-Brigade Toon 2 of 66, Radiant Typhoon 3 of 54 (the others 28–43).
- **watch — no new games from the app** since 29 Nov (follow: all 5,661 from the cache).
- **by design — arena**: everything pending after 1–2 runs (move policy 0.528 ± 0.035, value
  network 0.510 ± 0.034, half strength 0.496 ± 0.032, non-engine timing 0.465 ± 0.041).
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46308094600 — 29 Nov, 21:43–02:51 (Rome), scheduled (the 19:29 slot)

Built 6cdc81a. Success; kept 309719f (non-engine values, deck library).
Added afterwards from the run's logs.

- **open — 9 stuck games** (selfplay4, selfplay5 ×2, selfplay6 ×2, selfplay7, selfplay8, arena1,
  arena7): the most so far, as on 29 Nov 08:44 (7).
- **watch — three parts rejected at 4 runs, all at 0.50**: value network 0.505 ± 0.018, its half
  strength 0.501 ± 0.021, non-engine timing 0.499 ± 0.021. The networks trained lately play no
  better than the ones in use; worth a look at what they learn from if it keeps happening.
- **open — one start position replayed over and over**: 3,826 of 40,970 positions (9%).
- **open — the schedule**: 2 h 14 min late; the 13:29 slot came during the morning run and never ran.
- **watch — going second rarely wins**: Unchained 2 of 44, Toon 6 of 57, Tri-Brigade Toon 7 of 66,
  Radiant Typhoon 7 of 44.
- **watch — fewer positions**: 40,970 (50,610 on 28 Nov): the stuck and slow moves cost self-play time.
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46239349254 — 29 Nov, 08:44–13:48 (Rome), scheduled (the 07:29 slot)

Built 47024fc. Success; kept 6cdc81a (non-engine values, the format's decks, end boards, deck library).
Added afterwards from the run's logs.

- **open — 7 stuck games** (selfplay1, 2, 3, 7, arena1, 5, 6): up from 2, the first run with Toon
  (toon_diaz) in the format next to Tri-Brigade Toon.
- **by design — move policy rejected** after 4 runs (0.478 ± 0.024).
- **open — one start position replayed over and over**: 3,968 of 44,922 positions (9%).
- **open — the schedule**: 1 h 15 min late; the 01:29 slot came during the night run and never ran.
- **watch — going second rarely wins**: Toon 3 of 61, Unchained 2 of 40, Tri-Brigade Toon 5 of 66.
- **watch — arena 86 min** (it was 50–70): more parts tested and stuck processes waiting out their time.
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46203306444 — 29 Nov, 00:47–05:34 (Rome), scheduled (the 19:29 slot of 28 Nov)

Built 4c1e534. Success; kept 47024fc (non-engine values, end boards, deck library).
Added afterwards from the run's logs.

- **open — 2 stuck games** (selfplay6, selfplay7), as on 28 Nov.
- **noted — ml-data at 246 assets** before the run packed it (127 Deepen uploads from the app): the
  packing brought it back down; it keeps the release far from 1000.
- **open — one start position replayed over and over**: 3,950 of 41,748 positions (9%).
- **open — the schedule**: started 5 h 18 min late.
- **watch — going second rarely wins**: Unchained 1 of 39, Tri-Brigade Toon 3 of 69.
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46161246226 — 28 Nov, 16:42–21:35 (Rome), scheduled (the 13:29 slot)

Built ed67ff5. Success; kept 4c1e534 (non-engine values, the format's decks, end boards, deck library).
Added afterwards from the run's logs.

- **watch — follow took 66 min again**: the follow cache was rebuilt (0 of 5,655 games from it),
  because its key includes data/value_net.json, which the previous run changed (the half-strength
  value network was kept). Every kept value network costs one full follow; the cache was used again
  the next run (6 games to follow).
- **open — 1 stuck game** (selfplay2), as on 28 Nov.
- **open — one start position replayed over and over**: 4,016 of 41,872 positions (10%).
- **open — the schedule**: 3 h 13 min late.
- **noted — 3 slow games from the app's training** (`local-slow-*`, 18:09–18:39): games cut at their
  10-minute limit (7, 3 and 7 turns), no stuck or cancelled move; their replays are uploaded.
- **watch — going second rarely wins**: Unchained 1 of 41, Tri-Brigade Toon 8 of 62, Radiant Typhoon
  9 of 42.
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.

## night-46093543091 — 28 Nov, 02:31–07:22 (Rome), scheduled (the 01:29 slot)

Built b3103b7. Success; kept 1d50909 (value network at half strength, non-engine timing, the format's
decks, end boards, deck libraries).

- **open — 3 stuck games** (`ci-stuck-46093543091-selfplay4`, `-selfplay7`, `-arena1`): a move
  that didn't return 120 s after being cancelled. Replayed here, the selfplay4 one (turn 1, P1
  chain) ends in 50 s, with the rules core's script budget stopping a card check twice: not a hang
  but a very slow move, because every one of the search's imagined games hits the same expensive
  check again, and CI's runners (4 games sharing the cores) are slower. Both new Toon decks were
  in the format this run (toon_diaz, tri-brigade-toon); Toon Black Luster Soldier's summon check
  is the known expensive one. Fix to make: remember a check that ran past the budget and fail it
  at once the next times, instead of spending the budget on it in every game.
- **open — one start position replayed over and over**: self-play starts 25% of its games from
  real start positions, and there is only 1 (`app/starts.jsonl`: both decks known, which YGO Omega
  replays almost never give). 4,270 of 50,610 positions (8%) come from that one position, which
  weighs it far too much in training. Fix to make: use a start position at most a few times a run,
  or drop the share when there are fewer than ~50.
- **watch — going second rarely wins for some decks**: Unchained 2 of 47 going-second lines won,
  Tri-Brigade Toon 6 of 57, Toon 4 of 61 (the others 10–44). These decks are grind decks going
  second (the bot plays them for card advantage); worth watching that the share doesn't fall
  further for the others.
- **by design — move policy pending** (0.500 ± 0.051, 1 run): a new policy, tested again next run.
- **by design — value network pending** (0.524 ± 0.033, 1 run), its half-strength copy kept
  (0.537 ± 0.022 over 3 runs).
- **watch — no new uploaded games**: 5,635 games followed, all from the follow cache (0 to
  follow, under a minute): the app sent no new games since the previous run.
- **harmless — 65 Node DEP0005 `Buffer()` warnings** from GitHub's own tools.

## night-46037060599 — 27 Nov, 17:51–22:23 (Rome), scheduled (the 13:29 slot)

Built 11fae26. Success; kept b3103b7 (non-engine timing, non-engine values, end boards).

- **open — the schedule**: this run is the 13:29 slot started 4 h 22 min late; the 19:29 slot
  came while it was running and never ran (as the 07:29 and 13:29 slots on 27 Nov). GitHub
  skips a scheduled run when one is in progress instead of queuing it, and starts slots hours
  late. Fix to consider: one slot every 6 hours leaves no room for a late start; fewer slots or
  a check that starts a skipped run when the previous one ends.
- **open — 1 stuck game** (`ci-stuck-46037060599-selfplay2`): turn 2, P0 to answer after Funny
  Dark Rabbit's chain (Toon). Same kind as the 28 Nov ones.
- **by design — move policy rejected**: 0.380 ± 0.049 after 40 pairs: clearly worse.
- **by design — value network rejected** after 4 runs (0.488 ± 0.019); its half-strength copy
  pending (0.498 ± 0.027, 2 runs).
- **watch — follow took 64 min**: the first run with the follow cache (it followed all 5,635
  games and kept them); the next run took under a minute.
- **open — one start position replayed over and over**: as on 28 Nov.
- **watch — going second rarely wins for some decks**: Unchained 2 of 38, Radiant Typhoon 11 of 53,
  Tri-Brigade Toon 15 of 68.
- **harmless — 65 Node DEP0005 `Buffer()` warnings**.
- **fixed (11fae26) — stuck Toon Black Luster Soldier games** of the 27 Nov 10:04 run: the rules
  core now stops a card script past its budget.
- **noted — 3 slow games from the app's training** (`local-slow-*`, 27 Nov 16:56–17:41): games cut at
  their 10-minute limit (2, 9 and 11 turns), sent by an app still on the engine before the watchdog.
