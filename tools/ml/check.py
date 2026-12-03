#!/usr/bin/env python3
"""The train job's check (the Learn workflow): which newly trained parts predict better than the
current ones, the candidate folder for the arena (with the parts still being tested from earlier
runs and the evaluator settings' proposal), candidate/changed.json and the `arena` output.

usage: check.py   (in the train job's folder: report.json, policy_report.json, ne_report.json,
                   new_*.json, pending/, data/, tools/ml/eval_params.json, teach/ (the Teach
                   queue and Filippo's answers, optional), build/ygoe-cli; $GITHUB_OUTPUT)
"""
import json, os, shutil
r = json.load(open("report.json"))
net_better = r["net_logloss"] < r["base_logloss"] - 0.002
print("value network, validation log-loss: evaluator", r["base_logloss"], "network", r["net_logloss"])
p = json.load(open("policy_report.json"))
# better overall, the real players' moves predicted no worse, the bots' searches at most 0.01 worse
# (learning from real players moves the policy a little away from the searches: the arena decides)
pol_better = bool(p) and p["policy_logloss"] < min(p["init_logloss"], p["rules_logloss"]) - 0.002 \
    and (not p.get("human_validation_examples") or p["human_policy_logloss"] <= p["human_init_logloss"]) \
    and p.get("selfplay_policy_logloss", 0) <= p.get("selfplay_init_logloss", 0) + 0.01
print("move policy, validation log-loss:", p)
t = json.load(open("ne_report.json"))
ne_better = bool(t) and t["timing_logloss"] < t["base_logloss"] - 0.002
print("non-engine timing, validation log-loss:", t)
# Filippo's answers to the Teach queue (engine/src/teach.h; the train job's teach/ folder): a new
# value network or policy that picks his answer on fewer of them than the current one isn't tested
# (it would unlearn what he taught)
import glob, subprocess
answers = sorted(glob.glob("teach/answers/*.jsonl"))
queue = "teach/review-queue.json"


def teach_check(net, pol, vs_net, vs_pol):
    if not answers or not os.path.exists(queue):
        return None
    cmd = ["build/ygoe-cli", "teach", "check", queue, *answers, "--net", net, "--policy", pol, "--vs-net", vs_net,
           "--vs-policy", vs_pol, "--iterations", "150", "--max", "100", "--out", "teach_check.json"]
    try:
        subprocess.run(cmd, check=True, timeout=1800)
        return json.load(open("teach_check.json"))
    except (subprocess.SubprocessError, OSError, ValueError) as e:
        print("teach check failed:", e)
        return None


cur_net = "data/value_net.json" if os.path.exists("data/value_net.json") else "none"
cur_pol = "data/policy.json" if os.path.exists("data/policy.json") else "none"
if pol_better:
    c = teach_check(cur_net, "new_policy.json", cur_net, cur_pol)
    if c and c["new"]["matched"] < c["old"]["matched"]:
        pol_better = False
        print(f"move policy: picks Filippo's answer on {c['new']['matched']} of {c['new']['checked']} positions, "
              f"the current one on {c['old']['matched']}: not tested")
if net_better:
    c = teach_check("new_net.json", cur_pol, cur_net, cur_pol)
    if c and c["new"]["matched"] < c["old"]["matched"]:
        net_better = False
        print(f"value network: picks Filippo's answer on {c['new']['matched']} of {c['new']['checked']} positions, "
              f"the current one on {c['old']['matched']}: not tested")
# the current bot on the held-out fifth of his answers (never trained on): "matches Filippo"
if answers and os.path.exists(queue):
    try:
        out = subprocess.run(["build/ygoe-cli", "teach", "check", queue, *answers, "--net", cur_net, "--policy", cur_pol,
                              "--iterations", "150", "--max", "100", "--held-out"], check=True, timeout=1800,
                             capture_output=True, text=True).stdout
        r = json.loads(out.strip().splitlines()[-1])["new"]
        if r["held_out"]:
            print(f"matches Filippo: {r['held_out_matched']} of {r['held_out']} held-out answered positions "
                  f"({100 * r['held_out_matched'] / r['held_out']:.0f}%)")
            os.makedirs("candidate", exist_ok=True)
            json.dump(r, open("candidate/teach-match.json", "w"))
    except (subprocess.SubprocessError, OSError, ValueError, IndexError, KeyError) as e:
        print("matches Filippo: not measured:", e)
# the candidate: what predicts better, the current one otherwise
os.makedirs("candidate", exist_ok=True)
if net_better:
    shutil.copy("new_net.json", "candidate/value_net.json")
elif os.path.exists("data/value_net.json"):
    shutil.copy("data/value_net.json", "candidate/value_net.json")
if pol_better:
    shutil.copy("new_policy.json", "candidate/policy.json")
elif os.path.exists("data/policy.json"):
    shutil.copy("data/policy.json", "candidate/policy.json")
if ne_better:
    shutil.copy("new_ne_timing.json", "candidate/nonengine_timing.json")
elif os.path.exists("data/nonengine_timing.json"):
    shutil.copy("data/nonengine_timing.json", "candidate/nonengine_timing.json")
# a part still being tested from earlier runs is tested again (its pairs add up), not
# tonight's new one
pending = {}
if os.path.exists("pending/state.json"):
    pending = json.load(open("pending/state.json"))
names = {"value_net": "value network", "value_net_half": "value network at half strength",
         "policy": "move policy", "nonengine_timing": "non-engine timing", "eval_params": "evaluator settings"}
carried = {}
for part, st in pending.items():
    if os.path.exists(f"pending/{part}.json"):
        shutil.copy(f"pending/{part}.json", f"candidate/{part}.json")
        carried[part] = st
        print(f"{names.get(part, part)}: still testing the one from run {st.get('since')} "
              f"({len(st.get('pairs', []))} pairs, {st.get('runs')} runs so far)")
json.dump(carried, open("candidate/pending.json", "w"))
# a new value network is also tested at half strength (its correction halved: one that
# predicts who wins better can still make the search's choices between moves noisier)
# (the one still being tested too, once: "half_tested" in its file says its half-strength
# copy was made)
half = "value_net_half" in carried
if (net_better or "value_net" in carried) and not half and os.path.exists("candidate/value_net.json"):
    n = json.load(open("candidate/value_net.json"))
    if not n.get("half_tested"):
        n["half_tested"] = True
        json.dump(n, open("candidate/value_net.json", "w"), separators=(",", ":"))
        h = dict(n)
        h["scale"] = float(n.get("scale", 1.0)) * 0.5
        json.dump(h, open("candidate/value_net_half.json", "w"), separators=(",", ":"))
        half = True
# evaluator settings (engine/src/eval_params.h): the proposal in tools/ml/eval_params.json
# is tested when it differs from the current one (data/) and from one already rejected
# (data/eval_params.rejected.json, written by the keep job)
def load(path):
    try:
        return json.load(open(path))
    except (OSError, ValueError):
        return None
proposal = load("tools/ml/eval_params.json")
params_new = "eval_params" in carried
if not params_new and proposal and proposal != load("data/eval_params.json") and proposal != load("data/eval_params.rejected.json"):
    shutil.copy("tools/ml/eval_params.json", "candidate/eval_params.json")
    params_new = True
    print("evaluator settings: testing the proposal", proposal)
net_better = net_better or "value_net" in carried
pol_better = pol_better or "policy" in carried
ne_better = ne_better or "nonengine_timing" in carried
# measured values are kept every run (they are measurements, not a bot change)
if os.path.exists("nonengine_values.json"):
    shutil.copy("nonengine_values.json", "candidate/nonengine_values.json")
json.dump({"value_net": net_better, "value_net_half": half, "policy": pol_better, "nonengine_timing": ne_better,
           "eval_params": params_new}, open("candidate/changed.json", "w"))
with open(os.environ["GITHUB_OUTPUT"], "a") as fh:
    fh.write(f"arena={'yes' if net_better or half or pol_better or ne_better or params_new else 'no'}\n")
