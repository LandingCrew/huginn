"""Need x effect associations from the player's real picks (selection log v3).

Offline and read-only on the repo. Writes, next to this script:
  pairs.csv                  every effects.csv pair, plus every unpaired (need, effect)
                             with >= 3 picks, per source
  obvious_pairs_verdict.csv  the 264 effects.csv pairs, one row each, verdict
  candidates.csv             unpaired associations whose interval excludes 1, deduplicated
  gear.csv                   worn-armour effects x picked effects
  needs_nothing.csv          per need: nothing records, picks while its episode was open
  results.json               counts, filters, permutation null, rates

Statistic (per need k, effect column j, source):
  For a pick decision d: choice set S_d (key/wheel: the shown page; menu: the
  held items off the page and not equipped, plus the chosen item), row weights
  w_i (key/wheel: the empirical pick rate of the row's key position for that
  source, a position offset; menu and the "uniform" variant: 1), and
    s_dj = sum_{i in S_d carrying j} w_i / sum_{i in S_d} w_i   (exposure share)
    O_dj = 1 if the chosen row carries j (cap_j > 0)
  The Mantel-Haenszel odds ratio for matched sets (one chosen row vs the rest)
    OR = sum_d O_dj (1 - s_dj) / sum_d (1 - O_dj) s_dj
  is exp(beta) of a conditional logit with the single feature "carries j": the
  odds that the pick carries j relative to the share of the set that does. A page
  crowded with j items neither inflates nor deflates it.
    OR_high over decisions with need_k >= 0.5, OR_low with need_k < 0.25
    lift = OR_high / OR_low
  Each side is shrunk with one pseudo-unit of exposure at the column's pooled OR,
  so a thin side pulls the lift towards 1. Interval: 95% percentile bootstrap over
  launches (whole launches resampled).
"""

from __future__ import annotations

import csv
import datetime as dt
import json
import math
import os
import sys
from collections import Counter, defaultdict

os.environ.setdefault("OMP_NUM_THREADS", "1")       # small matmuls: threading costs more than it gains
os.environ.setdefault("OPENBLAS_NUM_THREADS", "1")
os.environ.setdefault("MKL_NUM_THREADS", "1")
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = r"C:\Users\psuba\huginn"
sys.path.insert(0, os.path.join(REPO, "tools", "replay"))
from replay import iter_v3  # noqa: E402

LOG = os.path.join(REPO, "traces", "2026-10-10", "selections-v3-after-trace-04.jsonl")
CHAR = "FEFD1B039AC78799"
HIGH, LOW = 0.5, 0.25
B = 2000
B_NULL, N_PERM = 300, 20      # calibration check of the bootstrap rule
N_SHIFT = 2000                 # circular-shift permutations for per-pair p-values
FDR_Q = 0.10
ALPHA = 1.0
EXCLUDE_NAMES = {"Arcane Anchor"}  # LoreRim tome-learning transient spell (no cap)
F_HELD, F_EQUIP, F_SHOWN = 4, 8, 16
MIN_X, MIN_P, MIN_OE = 5, 5, 2.0

# Obvious pairs meant NEGATIVE (needs.csv obvious_effects "(negative)").
NEGATIVE = {("restore_pending_health", "restore_health"), ("restore_pending_health", "regen_health"),
            ("restore_pending_magicka", "restore_magicka"), ("restore_pending_magicka", "regen_magicka"),
            ("restore_pending_stamina", "restore_stamina"), ("restore_pending_stamina", "regen_stamina"),
            ("healing_blocked", "restore_health"), ("target_magicka_low", "defense_ward"),
            ("loadout_shield", "defense_ward"), ("mounted", "kind_spell")}

COMBAT = {"in_combat", "combat_onset", "enemy_count", "enemy_close", "enemy_mid", "enemy_far",
          "surrounded", "enemy_casting", "enemy_casting_fire", "enemy_casting_frost",
          "enemy_casting_shock", "target_caster", "target_archer", "target_health_low", "boss_fight",
          "target_magicka_low", "target_stamina_low", "health_falling", "magicka_burn", "stamina_burn",
          "physical_damage_rate", "fire_damage_rate", "frost_damage_rate", "shock_damage_rate",
          "magic_damage_rate", "combat_ended_recent", "downtime"}
LOADOUT = {"loadout_one_handed", "loadout_two_handed", "loadout_archery", "loadout_staff",
           "loadout_shield", "loadout_destruction", "loadout_conjuration", "loadout_restoration",
           "loadout_alteration", "loadout_illusion", "hands_empty"}


def confound_class(need):
    if need.startswith("target_"):
        return "combat/target"
    if need in COMBAT:
        return "combat"
    if need in LOADOUT:
        return "loadout"
    return ""


def parse_t(s):
    return dt.datetime.strptime(s[:19], "%Y-%m-%d %H:%M:%S")


def main():
    rng = np.random.default_rng(20261010)
    stats = {}
    decs = list(iter_v3([LOG], stats))
    heads = list({id(d["head"]): d["head"] for d in decs}.values())
    head = max(heads, key=lambda h: (len(h["cols"]), len(h["needs"])))
    cols, needs = head["cols"], head["needs"]
    for h in heads:  # 0.23.15 lacks self_harm*, deep_water_ahead came in 0.23.19
        assert set(h["cols"]) <= set(cols) and set(h["needs"]) <= set(needs)
    ci = {c: i for i, c in enumerate(cols)}
    ni = {n: i for i, n in enumerate(needs)}
    NC, NN = len(cols), len(needs)

    eff_rows = list(csv.DictReader(open(os.path.join(REPO, "docs", "architecture", "9-data", "effects.csv"),
                                        encoding="utf-8")))
    level = {r["id"]: r["level"] for r in eff_rows}
    obvious = {(n.strip(), r["id"]) for r in eff_rows for n in r["obvious_needs"].split(";") if n.strip()}
    assert len(obvious) == 264

    lore = [d for d in decs if d["list"] == "LoreRim-5" and d["char"] == CHAR]
    outcomes = Counter(d["out"] for d in lore)
    filt = Counter()
    picks = []
    for d in lore:
        if d["out"] == "nothing":
            continue
        if d["repeat"]:
            filt["repeat (30 s re-equip)"] += 1
        elif d["name"] in EXCLUDE_NAMES:
            filt["Arcane Anchor (transient tome spell)"] += 1
        elif d["chosen"] is None or d["chosen"]["cap"] is None:
            filt["chosen not in catalog"] += 1
        elif not d["ctx"]["pipe"]["ok"]:
            filt["pipe not ok"] += 1
        else:
            picks.append(d)
    nothing = [d for d in lore if d["out"] == "nothing"]

    span = defaultdict(lambda: [None, None])
    for d in lore:
        t = parse_t(d["utc"])
        s = span[d["launch"]]
        s[0] = t if s[0] is None or t < s[0] else s[0]
        s[1] = t if s[1] is None or t > s[1] else s[1]
    hours = sum((b - a).total_seconds() for a, b in span.values()) / 3600.0

    slot_w = {}
    for src in ("key", "wheel"):
        c = Counter(d["chosen"]["slot"] for d in picks if d["out"] == src and d["chosen"]["slot"] >= 0)
        tot = sum(c.values())
        slot_w[src] = {s: (c.get(s, 0) + 0.5) / (tot + 4.0) for s in range(8)}

    def capvec(row):
        v = np.zeros(NC, dtype=bool)
        for k in (row["cap"] or {}):
            v[ci[k]] = True
        return v

    def share(d, uniform):
        c = d["chosen"]
        if d["out"] in ("key", "wheel"):
            rows = [r for r in d["ctx"]["rows"] if r["flags"] & F_SHOWN and r["cap"] is not None]
            if not any(r is c for r in rows):
                rows.append(c)
            w = np.array([1.0 if uniform else slot_w[d["out"]].get(r["slot"], 0.05) for r in rows])
        else:
            rows = [r for r in d["ctx"]["rows"]
                    if r is not c and r["flags"] & F_HELD and not r["flags"] & F_SHOWN
                    and not r["flags"] & F_EQUIP and r["cap"] is not None]
            rows.append(c)
            w = np.ones(len(rows))
        M = np.array([capvec(r) for r in rows], dtype=float)
        return (w[:, None] * M).sum(0) / w.sum(), len(rows)

    launches = sorted({d["launch"] for d in lore})
    li = {l: i for i, l in enumerate(launches)}
    NL, P = len(launches), len(picks)
    NV = np.zeros((P, NN))
    O = np.zeros((P, NC))
    Sp = np.zeros((P, NC))
    Su = np.zeros((P, NC))
    WORN = np.zeros((P, NC))
    Lx = np.zeros(P, dtype=int)
    SRC = np.array([d["out"] for d in picks])
    names = [d["name"] for d in picks]
    set_sizes = defaultdict(list)
    menu_chosen_shown = 0
    for p, d in enumerate(picks):
        for k, v in d["ctx"]["need"].items():
            NV[p, ni[k]] = v
        O[p] = capvec(d["chosen"])
        Sp[p], n = share(d, False)
        Su[p], _ = share(d, True)
        set_sizes[d["out"]].append(n)
        Lx[p] = li[d["launch"]]
        if d["out"] == "menu" and d["chosen"]["flags"] & F_SHOWN:
            menu_chosen_shown += 1
        for r in d["ctx"]["rows"]:
            if r is not d["chosen"] and r["cap"] is not None and r["kind"] == "Armor" and r["flags"] & F_EQUIP:
                WORN[p] = np.maximum(WORN[p], capvec(r))
    HI = (NV >= HIGH).astype(float)
    LO = (NV < LOW).astype(float)
    incombat = NV[:, ni["in_combat"]]

    def accumulate(mask, S, Hi, Lo):
        """Per-launch sums, arrays (NL, rows, NC)."""
        A = O * (1 - S)
        Bm = (1 - O) * S
        X = (S > 0).astype(float)
        out = {k: np.zeros((NL, Hi.shape[1], NC)) for k in ("Ah", "Bh", "Al", "Bl", "Oh", "Ol", "Eh", "El", "Xh", "Xl")}
        out["Ap"] = np.zeros((NL, NC))
        out["Bp"] = np.zeros((NL, NC))
        for L in range(NL):
            m = mask & (Lx == L)
            if not m.any():
                continue
            h, l = Hi[m], Lo[m]
            for key, M in (("A", A[m]), ("B", Bm[m]), ("O", O[m]), ("E", S[m]), ("X", X[m])):
                out[key + "h"][L] = h.T @ M
                out[key + "l"][L] = l.T @ M
            out["Ap"][L] = A[m].sum(0)
            out["Bp"][L] = Bm[m].sum(0)
        return out

    def accumulate_total(mask, S, Hi, Lo):
        """As accumulate, summed over launches (one leading row): for permutations."""
        A, Bm, X = O[mask] * (1 - S[mask]), (1 - O[mask]) * S[mask], (S[mask] > 0).astype(float)
        h, l = Hi[mask], Lo[mask]
        out = {}
        for key, M in (("A", A), ("B", Bm), ("O", O[mask]), ("E", S[mask]), ("X", X)):
            out[key + "h"] = (h.T @ M)[None]
            out[key + "l"] = (l.T @ M)[None]
        out["Ap"], out["Bp"] = A.sum(0)[None], Bm.sum(0)[None]
        return out

    def lift_from(a, idx=None):
        S = {k: (v.sum(0) if idx is None else v[idx].sum(0)) for k, v in a.items()}
        orp = (a["Ap"].sum(0) + 0.05) / (a["Bp"].sum(0) + 0.05)
        orh = (S["Ah"] + ALPHA * orp) / (S["Bh"] + ALPHA)
        orl = (S["Al"] + ALPHA * orp) / (S["Bl"] + ALPHA)
        return orh / orl, orh, orl, S

    def evaluate(a, nb, boot_idx):
        lift, orh, orl, S = lift_from(a)
        boots = np.empty((nb,) + lift.shape, dtype=np.float32)
        for b in range(nb):
            boots[b] = lift_from(a, boot_idx[b])[0]
        return dict(lift=lift, orh=orh, orl=orl, S=S,
                    lo=np.percentile(boots, 2.5, axis=0), hi=np.percentile(boots, 97.5, axis=0))

    kw = (SRC == "key") | (SRC == "wheel")
    variants = {
        "key+wheel": (kw, Sp),
        "menu": (SRC == "menu", Sp),
        "key": (SRC == "key", Sp),
        "wheel": (SRC == "wheel", Sp),
        "key+wheel(uniform)": (kw, Su),
        "key+wheel|in_combat": (kw & (incombat >= HIGH), Sp),
        "key+wheel|out_of_combat": (kw & (incombat < LOW), Sp),
    }
    n_src = {name: int(m.sum()) for name, (m, _) in variants.items()}
    boot_idx = rng.integers(0, NL, size=(B, NL))
    results = {name: evaluate(accumulate(m, S, HI, LO), B, boot_idx) for name, (m, S) in variants.items()}

    # Circular-shift permutation (per launch, key+wheel and menu sequences apart,
    # picks in log order): the need sequence is rotated against the pick sequence,
    # which keeps the bursts and autocorrelation of both and breaks their alignment.
    groups = []
    for L in range(NL):
        for g in (kw, SRC == "menu"):
            idx = np.nonzero((Lx == L) & g)[0]
            if len(idx) > 1:
                groups.append(idx)

    def shifted():
        perm = np.arange(P)
        for idx in groups:
            perm[idx] = np.roll(idx, int(rng.integers(1, len(idx))))
        return perm

    PV_SOURCES = ("key+wheel", "menu", "key+wheel|in_combat", "key+wheel|out_of_combat")
    for name in PV_SOURCES:
        print("p-values:", name, file=sys.stderr, flush=True)
        m, S = variants[name]
        obs = np.abs(np.log(results[name]["lift"]))
        ge = np.zeros_like(obs)
        for _ in range(N_SHIFT):
            perm = shifted()
            lp = lift_from(accumulate_total(m, S, HI[perm], LO[perm]))[0]
            ge += np.abs(np.log(lp)) >= obs - 1e-12
        results[name]["p"] = (1 + ge) / (1 + N_SHIFT)

    def testable(S, k, j):
        if S["Xh"][k, j] == 0 or S["Xl"][k, j] == 0:
            return "no evidence (no exposure)"
        if (S["Xh"][k, j] < MIN_X or S["Xl"][k, j] < MIN_X or S["Oh"][k, j] + S["Ol"][k, j] < MIN_P
                or S["Oh"][k, j] + S["Eh"][k, j] < MIN_OE or S["Ol"][k, j] + S["El"][k, j] < MIN_OE):
            return "no evidence (too few)"
        return None

    def testable_mask(S):
        return ((S["Xh"] >= MIN_X) & (S["Xl"] >= MIN_X) & (S["Oh"] + S["Ol"] >= MIN_P)
                & (S["Oh"] + S["Eh"] >= MIN_OE) & (S["Ol"] + S["El"] >= MIN_OE))

    unpaired = np.ones((NN, NC), dtype=bool)
    for (n, c) in obvious:
        unpaired[ni[n], ci[c]] = False

    def bh(pvals):
        """Benjamini-Hochberg q-values for a 1-d array."""
        n = len(pvals)
        if n == 0:
            return pvals
        order = np.argsort(pvals)
        q = np.empty(n)
        prev = 1.0
        for rank in range(n, 0, -1):
            i = order[rank - 1]
            prev = min(prev, pvals[i] * n / rank)
            q[i] = prev
        return q

    # q-values: separately over the testable obvious pairs and the testable unpaired pairs
    for name in PV_SOURCES:
        r = results[name]
        r["q"] = np.full((NN, NC), np.nan)
        tm = testable_mask(r["S"])
        for fam in (unpaired, ~unpaired):
            sel = tm & fam
            r["q"][sel] = bh(r["p"][sel])

    def assoc(r, k, j):
        """positive / negative: bootstrap interval excludes 1 AND (where computed)
        the circular-shift p < 0.05 for an effects.csv pair, or BH q < FDR_Q for an
        unpaired one. 'weak+/-': interval excludes 1 but the permutation test does not agree."""
        t = testable(r["S"], k, j)
        if t:
            return t
        side = "positive" if r["lo"][k, j] > 1 else "negative" if r["hi"][k, j] < 1 else None
        if side is None:
            return "inconclusive"
        if "p" in r:
            ok = r["p"][k, j] < 0.05 if not unpaired[k, j] else r["q"][k, j] < FDR_Q
            if not ok:
                return "weak" + ("+" if side == "positive" else "-")
        return side

    def verdict(r, k, j, pair):
        a = assoc(r, k, j)
        want = "negative" if pair in NEGATIVE else "positive"
        if a.startswith("weak"):
            return "inconclusive (leans " + ("toward" if (a == "weak+") == (want == "positive") else "against") + ")"
        if a not in ("positive", "negative"):
            return a
        return "supported" if a == want else "contradicted"

    rate_h = {s: n / hours for s, n in n_src.items()}

    def extra_picks(r, k, j, name):
        """Picks of this source still needed for the interval to exclude 1, if the
        point estimate holds and the log-interval narrows as 1/sqrt(N). None:
        effectively null (|ln lift| < 0.1) or no exposure."""
        S = r["S"]
        if S["Xh"][k, j] == 0 or S["Xl"][k, j] == 0:
            return None
        lf, lo_, hi_ = r["lift"][k, j], r["lo"][k, j], r["hi"][k, j]
        n = n_src[name]
        if (lo_ > 1 or hi_ < 1) and not testable(S, k, j):
            return 0
        eff = abs(math.log(lf))
        half = (math.log(max(hi_, 1e-6)) - math.log(max(lo_, 1e-6))) / 2
        if eff < 0.1:
            return None
        need_n = n * (half / eff) ** 2
        pj = S["Oh"][k, j] + S["Ol"][k, j]   # the testability gate as a floor
        if pj < MIN_P:
            need_n = max(need_n, n * MIN_P / max(pj, 0.5))
        return max(0, int(math.ceil(need_n - n)))

    def items_for(mask_hi_need, j, srcmask):
        c = Counter(names[p] for p in np.nonzero(srcmask & mask_hi_need & (O[:, j] > 0))[0])
        if not c:
            return 0, "", "", ""
        name, n = c.most_common(1)[0]
        return len(c), name, round(n / sum(c.values()), 2), "; ".join(f"{a}:{b}" for a, b in c.most_common(4))

    # nothing records: doc 9's outside option over the onset page, for the need
    # whose episode ended. Counted per (ep.need, effect shown at onset).
    noth_k = Counter()
    noth_kj = np.zeros((NN, NC))
    for d in nothing:
        k = ni[d["ep"]["need"]]
        noth_k[k] += 1
        if not d["ctx"]["pipe"]["ok"]:
            continue
        shown = np.zeros(NC, dtype=bool)
        for r in d["ctx"]["rows"]:
            if r["flags"] & F_SHOWN and r["cap"] is not None:
                shown |= capvec(r)
        noth_kj[k] += shown
    ans_k = Counter()
    ans_kj = np.zeros((NN, NC))
    for p, d in enumerate(picks):
        for k in d["open"]:
            ans_k[k] += 1
            ans_kj[k] += O[p]

    # ---------------- pairs.csv ----------------
    rows_out = []
    for name in variants:
        r = results[name]
        S = r["S"]
        smask = variants[name][0]
        cand = (S["Oh"] + S["Ol"] >= 3) & (S["Xh"] > 0) & (S["Xl"] > 0)
        for k in range(NN):
            for j in range(NC):
                pair = (needs[k], cols[j])
                is_ob = pair in obvious
                if not is_ob and not cand[k, j]:
                    continue
                a = assoc(r, k, j)
                v = verdict(r, k, j, pair) if is_ob else {"positive": "candidate+", "negative": "candidate-",
                                                          "weak+": "inconclusive (weak+)",
                                                          "weak-": "inconclusive (weak-)"}.get(a, a)
                ex = extra_picks(r, k, j, name)
                n_items, top, share_, ilist = items_for(HI[:, k] > 0, j, smask)
                rows_out.append({
                    "need": needs[k], "effect": cols[j], "level": level.get(cols[j], ""),
                    "obvious": int(is_ob), "intended_sign": ("-" if pair in NEGATIVE else "+") if is_ob else "",
                    "source": name,
                    "n_high": int(S["Xh"][k, j]), "n_low": int(S["Xl"][k, j]),
                    "picks_high": int(S["Oh"][k, j]), "picks_low": int(S["Ol"][k, j]),
                    "exp_high": round(float(S["Eh"][k, j]), 2), "exp_low": round(float(S["El"][k, j]), 2),
                    "or_high": round(float(r["orh"][k, j]), 3), "or_low": round(float(r["orl"][k, j]), 3),
                    "lift": round(float(r["lift"][k, j]), 3),
                    "ci_lo": round(float(r["lo"][k, j]), 3), "ci_hi": round(float(r["hi"][k, j]), 3),
                    "verdict": v,
                    "p_shift": "" if "p" not in r else round(float(r["p"][k, j]), 4),
                    "q_bh": "" if "q" not in r or np.isnan(r["q"][k, j]) else round(float(r["q"][k, j]), 4),
                    "extra_picks_to_decide": "" if ex is None else ex,
                    "extra_hours_to_decide": "" if ex is None else round(ex / rate_h[name], 1),
                    "items_high": n_items, "top_item_high": top, "top_item_share": share_,
                    "items_high_list": ilist, "confound": confound_class(needs[k]),
                    "nothing_k_jshown": int(noth_kj[k, j]), "answers_k_j": int(ans_kj[k, j]),
                })
    with open(os.path.join(HERE, "pairs.csv"), "w", newline="", encoding="utf-8") as f:
        wr = csv.DictWriter(f, fieldnames=list(rows_out[0].keys()))
        wr.writeheader()
        wr.writerows(rows_out)

    # ---------------- obvious_pairs_verdict.csv ----------------
    overall = {}
    ob_rows = []
    for pair in sorted(obvious):
        n, c = pair
        k, j = ni[n], ci[c]
        vs = {s: verdict(results[s], k, j, pair) for s in variants}
        main_vs = [vs["key+wheel"], vs["menu"]]
        sup, con = "supported" in main_vs, "contradicted" in main_vs
        if sup and con:
            ov = "conflicting"
        elif sup:
            ov = "supported"
        elif con:
            ov = "contradicted"
        elif any(v.startswith("inconclusive") for v in main_vs):
            ov = "inconclusive"
        elif "no evidence (too few)" in main_vs:
            ov = "no evidence (too few)"
        else:
            ov = "no evidence (no exposure)"
        overall[pair] = ov
        rk, rm = results["key+wheel"], results["menu"]
        n_items, top, share_, ilist = items_for(HI[:, k] > 0, j, kw)
        exk = extra_picks(rk, k, j, "key+wheel")
        exm = extra_picks(rm, k, j, "menu")
        row = {"need": n, "effect": c, "intended_sign": "-" if pair in NEGATIVE else "+", "verdict": ov}
        for s in variants:
            row["v_" + s] = vs[s]
        for tag, r in (("kw", rk), ("menu", rm), ("kwU", results["key+wheel(uniform)"]),
                       ("kwC", results["key+wheel|in_combat"]), ("kwP", results["key+wheel|out_of_combat"])):
            row.update({f"{tag}_lift": round(float(r["lift"][k, j]), 3), f"{tag}_ci_lo": round(float(r["lo"][k, j]), 3),
                        f"{tag}_ci_hi": round(float(r["hi"][k, j]), 3),
                        f"{tag}_p": "" if "p" not in r else round(float(r["p"][k, j]), 4),
                        f"{tag}_picks_high": int(r["S"]["Oh"][k, j]), f"{tag}_picks_low": int(r["S"]["Ol"][k, j]),
                        f"{tag}_exp_high": round(float(r["S"]["Eh"][k, j]), 2),
                        f"{tag}_exp_low": round(float(r["S"]["El"][k, j]), 2)})
        row.update({"kw_items_high": n_items, "kw_items_list": ilist,
                    "kw_extra_picks": "" if exk is None else exk,
                    "kw_extra_hours": "" if exk is None else round(exk / rate_h["key+wheel"], 1),
                    "menu_extra_picks": "" if exm is None else exm,
                    "menu_extra_hours": "" if exm is None else round(exm / rate_h["menu"], 1),
                    "nothing_k_jshown": int(noth_kj[k, j]), "answers_k_j": int(ans_kj[k, j])})
        ob_rows.append(row)
    with open(os.path.join(HERE, "obvious_pairs_verdict.csv"), "w", newline="", encoding="utf-8") as f:
        wr = csv.DictWriter(f, fieldnames=list(ob_rows[0].keys()))
        wr.writeheader()
        wr.writerows(ob_rows)

    # ---------------- candidates.csv (unpaired) ----------------
    cands = []
    for name in ("key+wheel", "menu"):
        r = results[name]
        smask = variants[name][0]
        for k in range(NN):
            for j in range(NC):
                pair = (needs[k], cols[j])
                if pair in obvious:
                    continue
                a = assoc(r, k, j)
                if a not in ("positive", "negative"):
                    continue
                n_items, top, share_, ilist = items_for(HI[:, k] > 0, j, smask)
                strat = {}
                if name == "key+wheel":
                    for s in ("key+wheel(uniform)", "wheel", "key+wheel|in_combat", "key+wheel|out_of_combat"):
                        strat[s] = assoc(results[s], k, j)
                    other = assoc(results["menu"], k, j)
                else:
                    other = assoc(results["key+wheel"], k, j)
                strength = math.log(r["lo"][k, j]) if a == "positive" else -math.log(r["hi"][k, j])
                cands.append({
                    "source": name, "need": needs[k], "effect": cols[j], "level": level.get(cols[j], ""),
                    "direction": "+" if a == "positive" else "-",
                    "lift": round(float(r["lift"][k, j]), 3), "ci_lo": round(float(r["lo"][k, j]), 3),
                    "ci_hi": round(float(r["hi"][k, j]), 3),
                    "picks_high": int(r["S"]["Oh"][k, j]), "picks_low": int(r["S"]["Ol"][k, j]),
                    "exp_high": round(float(r["S"]["Eh"][k, j]), 2), "exp_low": round(float(r["S"]["El"][k, j]), 2),
                    "n_high": int(r["S"]["Xh"][k, j]), "n_low": int(r["S"]["Xl"][k, j]),
                    "p_shift": round(float(r["p"][k, j]), 4), "q_bh": round(float(r["q"][k, j]), 4),
                    "strength": round(strength, 3), "items_high": n_items, "top_item_share": share_,
                    "items_high_list": ilist, "confound": confound_class(needs[k]),
                    "other_source": other,
                    "uniform": strat.get("key+wheel(uniform)", ""), "wheel": strat.get("wheel", ""),
                    "in_combat_only": strat.get("key+wheel|in_combat", ""),
                    "out_of_combat_only": strat.get("key+wheel|out_of_combat", ""),
                })
    # dedupe clones: same need, direction and picked-item signature -> keep the strongest column
    best = {}
    for c in cands:
        key = (c["source"], c["need"], c["direction"], c["items_high_list"])
        prev = best.get(key)
        n_cl = (prev["clones"] if prev else 0) + 1
        if prev is None or c["strength"] > prev["strength"]:
            best[key] = dict(c)
        best[key]["clones"] = n_cl
        if prev is not None and best[key] is not prev:
            best[key]["clone_cols"] = (prev.get("clone_cols", prev["effect"]) + "|" + c["effect"])[:200]
        elif prev is not None:
            prev["clone_cols"] = (prev.get("clone_cols", prev["effect"]) + "|" + c["effect"])[:200]
    ded = sorted(best.values(), key=lambda c: (c["source"], -c["strength"]))
    for c in ded:
        c.setdefault("clone_cols", c["effect"])
    with open(os.path.join(HERE, "candidates.csv"), "w", newline="", encoding="utf-8") as f:
        wr = csv.DictWriter(f, fieldnames=list(ded[0].keys()))
        wr.writeheader()
        wr.writerows(ded)

    # ---------------- permutation null (multiplicity) ----------------
    # Shuffle need vectors among picks of the same source within a launch: breaks
    # need<->pick, keeps each launch's mix. Count pairs whose interval excludes 1.
    def count_hits(r):
        S = r["S"]
        ok = ((S["Xh"] >= MIN_X) & (S["Xl"] >= MIN_X) & (S["Oh"] + S["Ol"] >= MIN_P)
              & (S["Oh"] + S["Eh"] >= MIN_OE) & (S["Ol"] + S["El"] >= MIN_OE))
        hit = ok & ((r["lo"] > 1) | (r["hi"] < 1))
        return int((hit & unpaired).sum()), int((ok & unpaired).sum()), int((hit & ~unpaired).sum()), int((ok & ~unpaired).sum())

    null = {}
    bidx = boot_idx[:B_NULL]
    for name in ("key+wheel", "menu"):
        m, S = variants[name]
        obs = count_hits(evaluate(accumulate(m, S, HI, LO), B_NULL, bidx))
        counts = []
        for _ in range(N_PERM):
            perm = shifted()
            counts.append(count_hits(evaluate(accumulate(m, S, HI[perm], LO[perm]), B_NULL, bidx)))
        null[name] = {"observed_unpaired_hits": obs[0], "testable_unpaired": obs[1],
                      "observed_obvious_hits": obs[2], "testable_obvious": obs[3],
                      "null_unpaired_hits_mean": round(float(np.mean([c[0] for c in counts])), 1),
                      "null_unpaired_hits_p90": float(np.percentile([c[0] for c in counts], 90)),
                      "null_testable_unpaired_mean": round(float(np.mean([c[1] for c in counts])), 1),
                      "null_obvious_hits_mean": round(float(np.mean([c[2] for c in counts])), 1),
                      "B_null": B_NULL, "permutations": N_PERM}

    # ---------------- gear.csv: worn armour effects x picked effects ----------------
    worn_cols = [e for e in range(NC) if 0 < WORN[:, e].sum() < P]
    grows = []
    for name in ("key+wheel", "menu"):
        m, S = variants[name]
        Hi = WORN[:, worn_cols]
        r = evaluate(accumulate(m, S, Hi, 1 - Hi), B, boot_idx)
        for ei, e in enumerate(worn_cols):
            for j in range(NC):
                if testable(r["S"], ei, j):
                    continue
                a = "positive" if r["lo"][ei, j] > 1 else "negative" if r["hi"][ei, j] < 1 else "inconclusive"
                n_items, top, share_, ilist = items_for(WORN[:, e] > 0, j, m)
                grows.append({"worn_effect": cols[e], "pick_effect": cols[j], "source": name,
                              "n_high": int(r["S"]["Xh"][ei, j]), "n_low": int(r["S"]["Xl"][ei, j]),
                              "picks_high": int(r["S"]["Oh"][ei, j]), "picks_low": int(r["S"]["Ol"][ei, j]),
                              "exp_high": round(float(r["S"]["Eh"][ei, j]), 2),
                              "exp_low": round(float(r["S"]["El"][ei, j]), 2),
                              "lift": round(float(r["lift"][ei, j]), 3), "ci_lo": round(float(r["lo"][ei, j]), 3),
                              "ci_hi": round(float(r["hi"][ei, j]), 3), "assoc": a,
                              "worn_share_of_picks": round(float(WORN[m, e].mean()), 3),
                              "items_high_list": ilist})
    with open(os.path.join(HERE, "gear.csv"), "w", newline="", encoding="utf-8") as f:
        wr = csv.DictWriter(f, fieldnames=list(grows[0].keys()))
        wr.writeheader()
        wr.writerows(grows)

    # ---------------- needs_nothing.csv ----------------
    with open(os.path.join(HERE, "needs_nothing.csv"), "w", newline="", encoding="utf-8") as f:
        wr = csv.writer(f)
        wr.writerow(["need", "nothing_records", "picks_while_open", "picks_with_need_high", "picks_with_need_low"])
        for k in range(NN):
            wr.writerow([needs[k], noth_k[k], ans_k[k], int(HI[:, k].sum()), int(LO[:, k].sum())])

    summary = {
        "log": LOG, "decisions_total": len(decs), "reader_stats": stats,
        "excluded_other_char_or_list": len(decs) - len(lore),
        "lorerim_char_outcomes": dict(outcomes), "filtered_picks": dict(filt),
        "picks_used": n_src, "nothing_records": len(nothing), "launches": launches,
        "logged_hours_first_to_last_record": round(hours, 2),
        "picks_per_hour": {k: round(v, 1) for k, v in rate_h.items()},
        "menu_picks_of_a_shown_item": menu_chosen_shown,
        "choice_set_size_mean": {k: round(float(np.mean(v)), 1) for k, v in set_sizes.items()},
        "slot_weights": slot_w,
        "worn_armour_columns_that_vary": [cols[e] for e in worn_cols],
        "obvious_overall": dict(Counter(overall.values())),
        "obvious_by_source": {s: dict(Counter(verdict(results[s], ni[n], ci[c], (n, c)) for n, c in obvious))
                              for s in variants},
        "permutation_null": null,
        "candidates_dedup": dict(Counter(f'{c["source"]} {c["direction"]}' for c in ded)),
    }
    with open(os.path.join(HERE, "results.json"), "w", encoding="utf-8") as f:
        json.dump(summary, f, indent=1, default=str)
    print(json.dumps(summary, indent=1, default=str))


if __name__ == "__main__":
    main()
