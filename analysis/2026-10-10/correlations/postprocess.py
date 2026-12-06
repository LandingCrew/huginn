"""Refines the sample-size columns written by analyze.py (cheap; no re-fit).

analyze.py's extra_picks uses only the bootstrap interval, so a pair whose
interval already excludes 1 but whose circular-shift p is 0.05-0.3 reads "0".
Here, for every testable row with a p-value, the picks still needed are
  n' = n * (z_0.975 / z_p)^2,  z_p = Phi^-1(1 - p/2)
(the test statistic grows as sqrt(n) if the effect holds), and the larger of the
two estimates is kept. Rewrites pairs.csv and obvious_pairs_verdict.csv in place
and adds the column extra_basis (ci | p | gate | decided).
"""

import csv
import json
import os
from statistics import NormalDist

HERE = os.path.dirname(os.path.abspath(__file__))
Z975 = NormalDist().inv_cdf(0.975)
res = json.load(open(os.path.join(HERE, "results.json")))
N = res["picks_used"]
RATE = res["picks_per_hour"]


def p_based(n, p):
    p = max(float(p), 1e-9)
    if p >= 0.999:
        return None
    z = NormalDist().inv_cdf(1 - p / 2)
    return max(0, int(round(n * (Z975 / z) ** 2 - n)))


def refine(verdict, p, ci_extra, n):
    decided = verdict in ("supported", "contradicted", "candidate+", "candidate-")
    if decided:
        return 0, "decided"
    if verdict.startswith("no evidence (no"):
        return None, ""
    if p in ("", None) or verdict.startswith("no evidence"):
        return (None if ci_extra in ("", None) else int(ci_extra)), ("gate" if verdict.startswith("no evidence") else "ci")
    pb = p_based(n, p)
    ce = None if ci_extra in ("", None) else int(ci_extra)
    cands = [x for x in (pb, ce) if x is not None]
    if not cands:
        return None, ""
    best = max(cands)
    return best, ("p" if best == pb else "ci")


# pairs.csv
path = os.path.join(HERE, "pairs.csv")
rows = list(csv.DictReader(open(path, encoding="utf-8")))
for r in rows:
    ex, basis = refine(r["verdict"], r.get("p_shift", ""), r["extra_picks_to_decide"], N[r["source"]])
    r["extra_picks_to_decide"] = "" if ex is None else ex
    r["extra_hours_to_decide"] = "" if ex is None else round(ex / RATE[r["source"]], 1)
    r["extra_basis"] = basis
with open(path, "w", newline="", encoding="utf-8") as f:
    w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
    w.writeheader()
    w.writerows(rows)

# obvious_pairs_verdict.csv
path = os.path.join(HERE, "obvious_pairs_verdict.csv")
rows = list(csv.DictReader(open(path, encoding="utf-8")))
for r in rows:
    for tag, src, vcol in (("kw", "key+wheel", "v_key+wheel"), ("menu", "menu", "v_menu")):
        ex, basis = refine(r[vcol], r[f"{tag}_p"], r[f"{tag}_extra_picks"], N[src])
        r[f"{tag}_extra_picks"] = "" if ex is None else ex
        r[f"{tag}_extra_hours"] = "" if ex is None else round(ex / RATE[src], 1)
        r[f"{tag}_extra_basis"] = basis
with open(path, "w", newline="", encoding="utf-8") as f:
    w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
    w.writeheader()
    w.writerows(rows)
print("ok")
