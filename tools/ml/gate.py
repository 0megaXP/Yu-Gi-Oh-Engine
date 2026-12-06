#!/usr/bin/env python3
"""The Learn workflow's gate: whether this run goes, and how long it waits first.

usage: gate.py <runs.json> --me RUN_ID [--parent RUN_ID] [--chained true|false] [--event NAME] [--now ISO]

runs.json: `gh api repos/<repo>/actions/workflows/ml.yml/runs?per_page=30`. Prints one JSON line:
{"busy": other runs going, "stuck": ids of runs queued over 30 minutes (never started: GitHub lost
them; not counted as going, the gate tries to cancel them), "ended": minutes since the last real run
ended, "parent_min": how long the run that started this one has been going, "wait": seconds to wait
before going, "go": bool}.

- Another run going (not this one, not the parent that started it and is still finishing): no. A run
  still queued over 30 minutes after it was created never started (on 5 Dec one stayed queued for 14
  hours with no jobs, and every check stood aside for it): it's stuck, not going.
- Started by the previous run as it ended (chained): go at once; only if that run lasted under
  30 minutes (it failed early: a broken build would start run after run) wait an hour first.
- Started by hand: go.
- The hourly schedule (the backup for a broken chain): go when the last real run (one that lasted
  over 30 minutes; the gate checks take one) ended over an hour ago.
"""
import argparse
import datetime
import json
import sys


def t(s):
    return datetime.datetime.fromisoformat(s.replace("Z", "+00:00"))


def decide(runs, me, parent=0, chained=False, event="schedule", now=None):
    now = now or datetime.datetime.now(datetime.timezone.utc)
    busy = 0
    stuck = []
    last, parent_min = None, 100000
    for r in runs:
        if r["id"] not in (me, parent) and r["status"] in ("in_progress", "queued", "waiting", "pending", "requested"):
            created = r.get("created_at") or r.get("run_started_at")
            if r["status"] != "in_progress" and created and (now - t(created)).total_seconds() > 1800:
                stuck.append(r["id"])
            else:
                busy += 1
        if r["id"] == me or not r.get("run_started_at"):
            continue
        if r["id"] == parent:
            parent_min = int((now - t(r["run_started_at"])).total_seconds() / 60)
        if r["status"] != "completed" or (t(r["updated_at"]) - t(r["run_started_at"])).total_seconds() < 1800:
            continue
        e = t(r["updated_at"])
        last = e if last is None or e > last else last
    ended = int((now - last).total_seconds() / 60) if last else 100000
    wait = 3600 if chained and busy == 0 and parent_min < 30 else 0
    go = busy == 0 and (event == "workflow_dispatch" or ended >= 60)
    return {"busy": busy, "stuck": stuck, "ended": ended, "parent_min": parent_min, "wait": wait, "go": go}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("runs")
    ap.add_argument("--me", type=int, required=True)
    ap.add_argument("--parent", type=int, default=0)
    ap.add_argument("--chained", default="false")
    ap.add_argument("--event", default="schedule")
    ap.add_argument("--now")
    a = ap.parse_args()
    runs = json.load(open(a.runs) if a.runs != "-" else sys.stdin)["workflow_runs"]
    now = t(a.now) if a.now else None
    print(json.dumps(decide(runs, a.me, a.parent, a.chained == "true", a.event, now)))


if __name__ == "__main__":
    main()
