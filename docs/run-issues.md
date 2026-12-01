# Learn run issues

Everything that went wrong, or looked wrong, in the nightly Learn runs (`.github/workflows/ml.yml`),
newest run first. The run report (the scheduled task that reports each run) adds a section here for
every run it reports; fixes are noted on the issue they fix.

Status: **open** (not dealt with), **watch** (expected, or to check again on the next runs),
**fixed** (with the commit), **by design** (how it is meant to work).

**Fixed on 30 Nov (411f51e)**, for the runs from 1 Dec on: the stuck games (the rules core's script
budget counts time now: the stuck moves of 29-30 Nov end in 3-14 s), one start position replayed
over and over (the share scales with how many there are), the schedule (an hourly gate instead of
fixed slots), and the follow cache re-following every game after a kept value network.

**Fixed on 1 Dec**: the schedule, again (the hourly cron never fired after 411f51e): each run now
starts the next one as it ends, waiting until 5 h 45 min after its start; the hourly cron is a backup.

---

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
