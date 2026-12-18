"""R6 trial fit: dataset builder, the conditional logit (doc 9 / theory page), baselines,
an L-BFGS optimiser and the metrics. numpy; the fits' loss on the GPU through CuPy with
HUGINN_FIT_GPU=on|auto (DeviceLoss, Model.objective).

Model (theory page, 'Model and notation', P11):
    s_i(d)  = n(d)^T Theta c_i  +  b_i  +  w . f_i(d)    (f = baseline row features, optional)
    menu    : items in H \\ A get  s_i - kappa
    outside : u0(d) = theta_out . n(d) + theta_out0        (only in the 3-outcome fit)
    P(y)    = exp(s_y) / (exp(u0) + sum_A exp(s_j) + sum_{H\\A} exp(s_j - kappa))
Priors: Theta_kj ~ N(theta0_kj, sigma^2) with theta0 = 0 except the obvious pairs of
effects.csv (theta0 = +T0, -T0 for a need written "-need", overshoot_* pairs 0: the
logged overshoot is signed and not curved; times PAIR_STRENGTH where it has one), sigma_obv for obvious pairs, sigma_dense
otherwise; b_i ~ N(0, sigma_b^2).
"""
import bisect
import csv
import datetime as dt
import fnmatch
import functools
import hashlib
import json
import math
import os
import sys
import warnings
from collections import Counter, defaultdict
from pathlib import Path

import numpy as np

from common import *

SIMONRIM = 'simonrim-essentails'
TRANSIENT = {'Arcane Anchor'}   # LoreRim tome-learning spell (memory: churn expected)

# The fit's code, for the result caches (data_key): a change to this file invalidates them.
CODE_KEY = hashlib.sha1(Path(__file__).read_bytes()).hexdigest()[:16]
DATA_KEY_VERSION = 1
# build() fields data_key leaves out: read only by the 'cheap' row feature (the slot classes of
# the v2 log; honest.py and export.py refuse it) or by nobody (v2ok). V2 is keyed since 0.23.54:
# the 'mults' feature (D5) reads it, and cv.py and honest.py both load the v2 log, so they
# still give the same key for the same decisions.
DATA_KEY_SKIP = ('v2ok', 'CLS', 'classes')


def data_key(S, obv=None):
    """A digest of everything a fit of S reads: every array and list of build()'s dataset (the
    caps, cross-features, needs, inputs, recent_<family>, choice sets, outcomes, launches, meta)
    but DATA_KEY_SKIP, the obvious pairs, and the fit code (CODE_KEY). Two runs with the same key
    fit the same thing; a v3.pkl rebuilt with other sensor data, an effects.csv change or a
    fitlib.py change gives another key."""
    h = hashlib.sha1(f'huginn-fit-data {DATA_KEY_VERSION} {CODE_KEY}\n'.encode())
    for k in sorted(S):
        if k in DATA_KEY_SKIP:
            continue
        v = S[k]
        h.update(f'{k}\0'.encode())
        if isinstance(v, np.ndarray) and v.dtype != object:
            h.update(f'{v.dtype.str}{v.shape}'.encode())
            h.update(np.ascontiguousarray(v).tobytes())
        else:
            h.update(repr(v.tolist() if isinstance(v, np.ndarray) else v).encode('utf-8', 'replace'))
    if obv is not None:
        h.update(repr(sorted(obv.items())).encode())
    h.update(repr(scoped_needs()).encode())   # 0.24.44: the need scope changes what is fitted
    h.update(repr(hand_needs()).encode())     # 0.24.69: so do the hand needs
    rules = bounds_on(S)
    if rules is not None:                     # the weight bounds (bounds.csv) when a fit of S reads them
        h.update(repr(('bounds', rules)).encode())
    return h.hexdigest()


# ---------------------------------------------------------------------------
# v2 join (context weights for the baselines)
# ---------------------------------------------------------------------------
def v2_unscored(c):
    """A v2 candidate row (a dict by `cols`) the old engine did not score. From R8.3 (0.24.0)
    until 0.24.19 the v2 record held every ranked candidate, and the ones the old floors dropped
    carried the default breakdown: util, ctx and corr 0 (src/learning/SelectionLog.cpp; from
    0.24.19 it writes only the kept rows again). A v2 record names no build, so the row is told
    by what the writer put in it: corr is the correlation multiplier, which the old scorer starts
    at 1 and only multiplies up, so no row it scored reads 0, and a record of any other build
    has no such row."""
    return c.get('util') == 0 and c.get('ctx') == 0 and c.get('corr') == 0


class V2Index(defaultdict):
    """load_v2's result: {picked form: [(utc, {candidate form: V2 tuple})]} (join_v2 joins a v3
    pick to its record), plus `appear`: {candidate form: [(utc, launch, gen, char, V2 tuple)]}
    in time order, every record the form was a scored candidate in (learner_before)."""
    def __init__(self):
        super().__init__(list)
        self.appear = defaultdict(list)


# The v2 candidate fields load_v2 keeps, in this order (a V2 tuple; 'cls' is the slot class).
V2_COLS = ('ctx', 'corr', 'potion', 'fav', 'cls', 'util', 'lambda', 'learn', 'est', 'alpha', 'rec', 'prior')
V2I = {c: i for i, c in enumerate(V2_COLS)}


def load_v2(path=None, since='2026-10-09 14'):
    """The v2 log's candidates by form, for the old-engine baselines and the learner features
    (common.v2_path when no path is given). Empty when there is no v2 log: those baselines then
    read NaN and the learner features 0. A candidate is a V2 tuple (V2_COLS): the context weight,
    the correlation / potion / favourite multipliers, the slot class, the utility, and the old
    learner's part: lambda(confidence), the learning score, the bandit estimate, its confidence
    alpha, the recency boost and the prior. The old scorer (src/learning/legacy/): util =
    ctx (1 + lambda learn) corr potion fav, learn = alpha est + (1 - alpha) prior + beta ucb + rec.
    Only the rows it scored are kept: a 0.24.0..0.24.18 record's zero rows are skipped
    (v2_unscored)."""
    idx = V2Index()
    path = path or v2_path()
    if path is None or not Path(path).exists():
        print('no v2 log (Huginn_Selections.jsonl): the context-weight baselines read NaN', file=sys.stderr)
        return idx
    for line in open(path, encoding='utf-8', errors='replace'):
        try:
            r = json.loads(line)
        except ValueError:
            continue
        if r.get('utc', '') < since or 'cands' not in r:
            continue
        cols = r['cols']
        cands = {}
        for c in r['cands']:
            c = dict(zip(cols, c))
            if v2_unscored(c):
                continue
            cl = 'FoodAny' if c['type'] == 'Food' else c['need']
            if c['form'] not in cands:
                cands[c['form']] = (c['ctx'], c['corr'], c['potion'], c['fav'], cl, c['util'],
                                    c.get('lambda', 0.0), c.get('learn', 0.0), c.get('est', 0.0),
                                    c.get('alpha', 0.0), c.get('rec', 0.0), c.get('prior', 0.0))
        t = T(r['utc'])
        idx[r['form']].append((t, cands))
        for f, c in cands.items():
            idx.appear[f].append((t, r.get('launch'), r.get('gen', 1), r.get('char'), c))
    for v in idx.appear.values():
        v.sort(key=lambda a: a[0])
    return idx


def learner_before(v2, form, t, launch, gen, char):
    """The V2 tuple of `form` in the latest v2 record strictly before t written for the same
    character (a record or decision without `char` matches any), or None. A dynamic (FF) form
    is looked for only in the same launch and load generation: its id means nothing in another
    load. (The R8 component test's carry-forward, 2026-10-29: the old learner's state of an item
    that is not a candidate in this pick's record.)"""
    lst = getattr(v2, 'appear', {}).get(form)
    if not lst:
        return None
    j = bisect.bisect_left([a[0] for a in lst], t) - 1
    ff = form.startswith('FF')
    while j >= 0:
        _, la, g, ch, c = lst[j]
        if (ch is None or char is None or ch == char) and (not ff or (la == launch and g == gen)):
            return c
        j -= 1
    return None


def join_v2(idx, d):
    best = None
    for t, cands in idx.get(d['form'], []):
        dt_ = abs((t - T(d['utc'])).total_seconds())
        if dt_ < 2 and (best is None or dt_ < best[0]):
            best = (dt_, cands)
    return best[1] if best else None


# ---------------------------------------------------------------------------
# obvious pairs
# ---------------------------------------------------------------------------
# 0.24.29: obvious pairs whose start is stronger than T0, as a multiple of it. The element
# pairs (a fire caster seen, a fire fight, fire damage -> resist_fire; frost, shock alike):
# at 1 x T0 a resist potion's one strong term (+0.8) was cancelled by the fit's
# consumable-in-combat terms, and on the 2026-11-09 log it ranked 21st-137th while a caster
# threw fire; at 2.5 it ranked in the top 8 in 52 of 78 such moments, and no resist potion
# rose in a fight with no element shown. The fit had no information on these pairs, so
# their start is what ships (configs/Huginn_Bootstrap.json carries the same values).
PAIR_STRENGTH = {(f'{s}_{e}' if s != 'damage_rate' else f'{e}_damage_rate', f'resist_{e}'): 2.5
                 for e in ('fire', 'frost', 'shock') for s in ('enemy_casting', 'target_element', 'damage_rate')}
# 0.24.39: the follower heal's start. The fit had no follower data and left
# ally_injured x restore_health_other at its prior (0.9996): a heal for a downed follower
# ranked 202nd of 219 (2026-11-13). 0.24.31 set it by hand in the shipped file
# (Huginn_Bootstrap.json provenance.hand_edits) to 4.19213, the value R6's fit gave
# health_deficit x restore_health -- a fixed number copied once, not tied to that weight:
# a refit that moves health_deficit x restore_health leaves this start where it is.
# Written here, a refit keeps it instead of putting it back to 1.0
# (docs/architecture/9-hand-tuned.md). Like every PAIR_STRENGTH entry it is a multiple of
# T0 (1 in the shipped fit), so cv.py's T0=0 / T0=2 variants scale it with every other
# obvious pair (to 0 and 8.38).
PAIR_STRENGTH[('ally_injured', 'restore_health_other')] = 4.19213


def obvious_pairs(needs, cols, path=EFFECTS_CSV):
    """{(k, j): theta0 / T0}: the sign of each obvious pair of effects.csv, times its
    PAIR_STRENGTH where it has one."""
    NI = {n: i for i, n in enumerate(needs)}; CI = {c: j for j, c in enumerate(cols)}
    out = {}
    with open(path, encoding='utf-8') as f:
        rows = list(csv.DictReader(f))
    for r in rows:
        for t in r['obvious_needs'].split(';'):
            t = t.strip()
            neg = t.startswith('-')   # 0.24.33: "-need" is a negative pair (heal_slow x in_combat)
            t = t.lstrip('-').strip()
            if t and t in NI and r['id'] in CI:
                sign = -1.0 if neg else 1.0
                if r['id'].startswith('overshoot_'):
                    sign = 0.0
                out[(NI[t], CI[r['id']])] = sign * PAIR_STRENGTH.get((t, r['id']), 1.0)
    return out


# ---------------------------------------------------------------------------
# need scope (0.24.44)
# ---------------------------------------------------------------------------
# A scoped need's theta[k, j] counts only on its obvious pairs' columns (sign != 0): the game
# leaves every other weight of its row out of the score, the explanation and the update
# (core/NeedScope.h, 0.24.43). Without the same rule here a refit learns lock_in_crosshair on
# timing_instant, delivery_self and school_alteration again: weights the game never reads,
# fitted to explain picks the rest of the model then explains less. needs.csv's `scope`
# column is the one list: make_need_ids.py generates it into NeedIds.h for NeedScope.h.
# Both files are read once per process (a cv or curve run builds hundreds of Models), so one
# run fits under one scope even if a csv is edited while it runs.
@functools.lru_cache(maxsize=None)
def scoped_needs(path=NEEDS_CSV):
    """The needs whose scope reads "obvious" in needs.csv, in csv order (a tuple: cached)."""
    with open(path, encoding='utf-8') as f:
        return tuple(r['id'] for r in csv.DictReader(f) if r.get('scope') == 'obvious')


@functools.lru_cache(maxsize=None)
def _scope_columns(names, path=EFFECTS_CSV):
    """{need: frozenset of the effect columns of its obvious pairs with sign != 0} for the
    needs named (a tuple), from effects.csv through obvious_pairs."""
    with open(path, encoding='utf-8') as f:
        cols = [r['id'] for r in csv.DictReader(f)]
    obv = obvious_pairs(names, cols, path)
    return {n: frozenset(cols[j] for (k, j), v in obv.items() if k == i and v != 0.0)
            for i, n in enumerate(names)}


# The hand needs (0.24.69): what is in hand (hands_empty and the loadout_* needs, needs.csv
# scope "hand") reach no narcotic, in any column: the game scores, explains and learns a
# narcotic's row without them (core/NeedScope.h Hand). 2026-12-18 09:54:48: a battleaxe drawn,
# out of a fight, and Skooma ranked first on loadout_two_handed x fortify_skill_two_handed and
# x fortify_vital_stamina. The rule is per row, so Model reads the hand needs' part of a
# narcotic's score and takes it off (hand_part).
@functools.lru_cache(maxsize=None)
def hand_needs(path=NEEDS_CSV):
    """The needs whose scope reads "hand" in needs.csv, in csv order (a tuple: cached)."""
    with open(path, encoding='utf-8') as f:
        return tuple(r['id'] for r in csv.DictReader(f) if r.get('scope') == 'hand')


def hand_rows(needs, K=None, hand=None):
    """K bool: whether row k of N is a hand need (a split copy '<need>@<segment>' is its need;
    rows past the names -- the bias need -- are not), or None when none is."""
    hand = set(hand_needs() if hand is None else hand)
    K = len(needs) if K is None else K
    out = np.zeros(K, dtype=bool)
    for k, n in enumerate(list(needs)[:K]):
        out[k] = n.split('@', 1)[0] in hand
    return out if out.any() else None


def narcotic_caps(S):
    """(ncap+1) bool: the cap rows carrying narcotic (> 0 in its presence column), or None when
    S has no such column or no such cap."""
    cols = list(S.get('cols', ()))
    if 'narcotic' not in cols:
        return None
    out = np.asarray(S['CapMat'])[:, cols.index('narcotic')] > 0
    return out if out.any() else None


def scope_reach(needs, cols, K=None, J=None, scoped=None, path=EFFECTS_CSV):
    """K x J bool: whether theta[k, j] counts (core/NeedScope.h Reaches), or None when no need
    is scoped. False only on a scoped need's row off its obvious pairs (sign != 0). A split
    copy '<need>@<segment>' (split_needs) is its need; a '<col>~strength' column
    (presence_grading) reads as its presence column, as the game's strength block does. Rows
    past the names (the bias need) and recent_<family> rows reach everything."""
    scoped = set(scoped_needs() if scoped is None else scoped)
    K = len(needs) if K is None else K
    J = len(cols) if J is None else J
    base_need = [n.split('@', 1)[0] for n in needs]
    rows = [k for k, n in enumerate(base_need) if n in scoped]
    if not rows:
        return None
    base_col = [c.split('~', 1)[0] for c in cols]
    reach_cols = _scope_columns(tuple(sorted(set(base_need[k] for k in rows))), path)
    reach = np.ones((K, J), dtype=bool)
    for k in rows:
        reach[k, :] = [c in reach_cols[base_need[k]] for c in base_col]
    return reach


# ---------------------------------------------------------------------------
# weight bounds (the buff-pairs design, 2026-12-06)
# ---------------------------------------------------------------------------
# bounds.csv, beside this file, is the one table: rows of (need pattern, column pattern, lower,
# upper, why). A pattern is an fnmatch glob (case-sensitive). The need pattern is matched against
# a theta row's name with any '@...' suffix taken off (a split copy 'need@0.23.51' is its need);
# the bias need's row is '(bias)'. A recency row ('recent_kind_potion@5s', any name starting
# 'recent_') is never bounded, whatever the glob (2026-12-07): its weights say what another use
# of a family just used is worth, and "just drank one, a second is worth less" is a negative
# weight on a buff column too. The column pattern is matched against the column with any
# '~strength' suffix taken off (the presence + strength block is bounded as its presence column).
# An empty lower or upper is no bound. A weight several rules match takes the tightest bounds
# (their intersection), so the order of the rows does not matter; contradicting rules are refused.
#
# lower == upper pins the weight: its prior centre is the bound, it is held there like a
# scoped or held weight (Model.fixed: no gradient, no prior term), and an obvious pair it pins is
# withdrawn (its prior sd becomes sigma_dense: export.py writes it as an ordinary dense 0, with
# the dense prior's precision 1 / sigma_dense^2, the variance the game gives a pinned weight on
# load: core/WeightBounds.h kPinnedVar, generated from this file's sig_dense). A prior centre
# outside a lower or upper bound is clipped into it. Bounded weights are optimised by lbfgs's
# projected variant (Model.box).
#
# When (HUGINN_FIT_BOUNDS = auto | on | off, default auto): auto fits under the bounds when
# synthetic decisions are merged (S has 'SYN', HUGINN_FIT_SYNTH) and without them otherwise, so a
# fit of the log alone is bit-identical to the fit before the bounds (the R6 and R8 numbers, the
# shipped bootstrap); on and off force it. A Model(bounds=...) argument overrides the variable.
BOUNDS_CSV = Path(__file__).with_name('bounds.csv')
BOUNDS_MODES = ('auto', 'on', 'off')
BIAS_ROW = '(bias)'
RECENT_ROW = 'recent_'        # a recency row's prefix: never bounded


@functools.lru_cache(maxsize=None)
def read_bounds(path=BOUNDS_CSV):
    """The rules of a bounds table: a tuple of (need glob, column glob, lower, upper)."""
    rules = []
    with open(path, encoding='utf-8', newline='') as f:
        for line, r in enumerate(csv.DictReader(f), 2):
            need = (r.get('need') or '').strip()
            if not need or need.startswith('#'):
                continue
            col = (r.get('column') or '').strip()
            lo_s, hi_s = (r.get('lower') or '').strip(), (r.get('upper') or '').strip()
            lo = float(lo_s) if lo_s else -math.inf
            hi = float(hi_s) if hi_s else math.inf
            if not col or math.isnan(lo) or math.isnan(hi) or lo > hi or (lo == -math.inf and hi == math.inf):
                raise ValueError(f'{path}:{line}: a rule needs a column and a lower <= upper, one of them set')
            rules.append((need, col, lo, hi))
    return tuple(rules)


def bounds_mode():
    m = (os.environ.get('HUGINN_FIT_BOUNDS') or 'auto').strip().lower()
    if m not in BOUNDS_MODES:
        raise ValueError(f'HUGINN_FIT_BOUNDS={m!r}: one of {BOUNDS_MODES}')
    return m


def bounds_on(S, bounds=None):
    """The bound rules a fit of S reads, or None (no bounds). bounds: None = HUGINN_FIT_BOUNDS
    (auto: on when S holds synthetic decisions); True / False = bounds.csv / none; a sequence of
    rules = those."""
    if bounds is False:
        return None
    if bounds is True:
        return read_bounds()
    if bounds is not None:
        return tuple(tuple(r) for r in bounds)
    m = bounds_mode()
    if m == 'off' or (m == 'auto' and not rule_synthetic(S)):
        return None
    return read_bounds()


def rule_synthetic(S):
    """Whether S holds synth.py's rule-labelled decisions (the weight bounds' `auto`): synthetic
    decisions other than missed.py's missed opportunities (MISSED), which assume no bound."""
    if 'SYN' not in S:
        return False
    if 'MISSED' not in S:
        return True
    return bool((np.asarray(S['SYN']) & ~np.asarray(S['MISSED'])).any())


def theta_bounds(needs, cols, rules, K=None, J=None):
    """(lo, hi), K x J: each theta weight's bounds under rules (-inf / inf where none applies).
    Rows past the names are the bias need ('(bias)'). A recent_<family> row is never bounded."""
    K = len(needs) if K is None else K
    J = len(cols) if J is None else J
    rown = [n.split('@', 1)[0] for n in needs][:K] + [BIAS_ROW] * max(0, K - len(needs))
    coln = [c.split('~', 1)[0] for c in cols][:J]
    lo, hi = np.full((K, J), -np.inf), np.full((K, J), np.inf)
    for need, col, a, b in rules:
        rm = np.array([fnmatch.fnmatchcase(n, need) and not n.startswith(RECENT_ROW) for n in rown], dtype=bool)
        cm = np.array([fnmatch.fnmatchcase(c, col) for c in coln], dtype=bool)
        if not rm.any() or not cm.any():
            continue
        sel = np.ix_(rm, cm)
        lo[sel] = np.maximum(lo[sel], a)
        hi[sel] = np.minimum(hi[sel], b)
    if (lo > hi).any():
        k, j = np.argwhere(lo > hi)[0]
        raise ValueError(f'bound rules contradict on {rown[k]} x {coln[j]}: [{lo[k, j]}, {hi[k, j]}]')
    return lo, hi


# ---------------------------------------------------------------------------
# dataset
# ---------------------------------------------------------------------------
def version(build):
    """The plugin version in a head's `build` ('0.23.40 (f7a02d2)' -> (0, 23, 40)), or in a
    version given on the command line ('0.23.41'); None when it does not read as one."""
    try:
        return tuple(int(x) for x in str(build).split()[0].split('.'))
    except (ValueError, IndexError):
        return None


# Columns whose meaning changed at a version while keeping their name (a rename is
# a new name, test_rename_is_a_new_name; these kept theirs so the fitted weights
# carry over). Logs on both sides of a change pool two quantities in one column:
# fit on one side (since= / until=), or read the pooled weight as a blend.
CAP_MEANING_CHANGES = {
    # the total healed (magnitude x duration) -> the rate (per second, or all
    # of it at once when instant); the total moved to total_restore_*
    '0.24.34': ('restore_health', 'restore_magicka', 'restore_stamina'),
}


def meaning_changes_spanned(builds):
    """The CAP_MEANING_CHANGES the given builds straddle: [(version, columns)], a build
    before the change and one at or after it both among them."""
    vs = [v for v in (version(b) for b in builds) if v is not None]
    if not vs:
        return []
    lo, hi = min(vs), max(vs)
    return [(v, cols) for v, cols in sorted(CAP_MEANING_CHANGES.items(), key=lambda kv: version(kv[0]))
            if lo < version(v) <= hi]


def segment_names(split_at):
    """Labels of the build segments split_at cuts ('0.23.41' -> ['<0.23.41', '>=0.23.41'])."""
    cuts = sorted(split_at, key=version)
    if not cuts:
        return ['all']
    return [f'<{cuts[0]}'] + [f'>={c}' + (f',<{n}' if n else '') for c, n in zip(cuts, cuts[1:] + [None])]


def build(D, include_nothing=True, latest_caps=False, v2=None, since=None, until=None, split_at=(),
          recency=(5.0, 30.0), laps='once'):
    """The dataset: one entry per decision, its choice set and the arrays the model reads.

    laps: the nothing records of lapped stretches (0.23.51: ep.why "lap", one record per
    need whose episode was open at a lap tick of the 60 s grid; core/NeedEpisodes.h).
      'once'  (default) one per LAP TICK (lap_tick: the records' launch, gen and utc; the
              stretches one tick cut are judged together and share one utc), so the k
              needs open then do not weigh one unanswered 60 s slice k times, while a pick
              is one record however many needs are on. The stretches of one tick do not
              all share a context: a stretch begun by a lap (ep.lap > 0) carries the
              previous lap's context, an episode's first stretch its onset's. The kept
              record is the lowest-seq one begun by a lap (its context is the slice's
              start), else the lowest-seq one.
      'all'   every one, as written.
      'none'  none: the data a build before 0.23.51 would have logged (ended episodes only).
    Ended-episode records (why "end", every record before 0.23.51) are kept as before. A
    record's meta carries ep_why ("end", "lap" or None for a pick).

    Build segmentation (the head's `build` of the segment that logged the decision):
      since, until  keep the decisions logged by plugin versions in [since, until] (both
                    inclusive, '0.23.41'; either may be None). A decision whose build does not
                    read as a version is kept only when neither is given.
      split_at      versions that cut the kept decisions into segments: SEG (per decision)
                    is the number of cuts at or below its version, `segments` their labels.
                    split_needs() turns that into per-segment need columns; the CV reports
                    its yardstick per segment too.
    recency: the time constants (s) of the recent_<family> features (doc 11 step 2): REC
    (decisions x features), exp(-dt / tau) for each effect family (and kind_*) of the item
    picked last in the launch when that pick is at most max(recency) s old; recency_names.
    Only the non-zero columns are kept. () skips them.
    IN (decisions x needs) holds each context's logged curve inputs (`ctx.in`, the value a
    need's response curve read), NaN where the context has none: the curve fit (curve.py)
    re-applies a curve to them."""
    needs, cols, caps, cross = D['needs'], D['cols'], D['caps'], D['cross']
    K, J = len(needs), len(cols)
    CI = {c: j for j, c in enumerate(cols)}
    # Cross-features that name an effect column scale that column; the others
    # (0.23.46: `covered`, not an effect column) go to arrays of their own.
    xpos = {i: n for n, i in enumerate(i for i, c in enumerate(cross) if c in CI)}
    xcol = np.array([CI[c] for c in cross if c in CI], dtype=int)
    COVIX = cross.index('covered') if 'covered' in cross else -1
    ncap = len(caps)
    CapMat = np.zeros((ncap + 1, J))                    # last row = no cap (not in catalog)
    for g, c in enumerate(caps):
        for j, v in c:
            CapMat[g, j] = v
    # latest cap per form (0.23.34 changed the tables): optional remap
    latest = {}
    if latest_caps:
        for key, c in sorted(D['ctxs'].items(), key=lambda kv: kv[1]['utc'] or ''):
            for r in c['rows']:
                if r[CAP] >= 0 and r[UID] == 0:
                    latest[r[FORM]] = r[CAP]
    decs = [d for d in D['decs'] if d['list'] != SIMONRIM and d['C'] is not None]
    decs = [d for d in decs if d['name'] not in TRANSIENT]
    if not include_nothing:
        decs = [d for d in decs if d['out'] != 'nothing']
    lo, hi = (version(since) if since else None), (version(until) if until else None)
    if lo is not None or hi is not None:
        decs = [d for d in decs if version(d['build']) is not None
                and (lo is None or version(d['build']) >= lo) and (hi is None or version(d['build']) <= hi)]
    if not decs:
        raise ValueError(f'no decisions to fit (builds {since or "any"} .. {until or "any"})')
    for v, changed in meaning_changes_spanned({d['build'] for d in decs}):
        warnings.warn(f"the kept logs straddle {v}, where {', '.join(changed)} changed meaning "
                      f"(CAP_MEANING_CHANGES): fit since='{v}', or until a build before it", stacklevel=2)
    if any(version(v) is None for v in split_at):
        raise ValueError(f'split_at: {list(split_at)} are not all versions (0.23.41)')
    cuts = sorted(version(v) for v in split_at)
    decs.sort(key=lambda d: (d['launch'], d['seq']))
    if laps not in ('once', 'all', 'none'):
        raise ValueError(f"laps: {laps!r} is not 'once', 'all' or 'none'")
    if laps != 'all':
        rep = {}
        if laps == 'once':
            for i, d in enumerate(decs):
                if ep_why(d) != 'lap':
                    continue
                k = lap_tick(d)
                better = (d['ep'].get('lap', 0) > 0, -i)
                if k not in rep or better > rep[k][0]:
                    rep[k] = (better, i)
        keep = {i for _, i in rep.values()}
        decs = [d for i, d in enumerate(decs) if ep_why(d) != 'lap' or i in keep]
        if not decs:
            raise ValueError('no decisions to fit (only lap records, and laps="none")')
    # Plackett-Luce: picks sharing a context (menu co-picks), in seq order
    taken = defaultdict(set)
    items = {}
    launches = sorted({d['launch'] for d in decs})
    LI = {l: i for i, l in enumerate(launches)}
    recs = []
    for d in decs:
        ch = d['chosen']
        rows = []
        seen = set()
        for r in d['rows']:
            fl = r[FLAGS]
            is_ch = r is ch
            key = (r[FORM], r[UID])
            if not is_ch:
                if key in taken[d['ctxkey']]:
                    continue
                if fl & F['equipped']:
                    continue
                if not fl & (F['shown'] | F['held'] | F['eligible']):
                    continue
            else:
                if d['out'] in ('key', 'wheel') and not fl & F['shown']:
                    pass  # 2+2 picks whose chosen row was not flagged shown: treated as on the page below
            if key in seen and not is_ch:
                continue
            seen.add(key)
            rows.append((r, is_ch))
        if d['out'] != 'nothing' and ch is not None:      # a missed opportunity (missed.py) chose no row
            taken[d['ctxkey']].add((ch[FORM], ch[UID]))
        recs.append((d, rows))
    R = max(len(rows) for d, rows in recs)
    Dn = len(recs)
    # Synthetic decisions (synth.py, merged by common.load when HUGINN_FIT_SYNTH names a
    # synth.pkl): W, SYN and BOFF exist only when there are some, so a dataset without them has
    # exactly the keys and arrays it always had (and the same data_key).
    has_syn = any(d.get('synthetic') for d, _ in recs)
    if has_syn:
        W = np.ones(Dn)                       # each decision's weight in the likelihood
        SYN = np.zeros(Dn, dtype=bool)        # trained on, never evaluated
        BOFF = np.zeros((Dn, R), dtype=bool)  # rows that read no b: every row of a synthetic decision
    # Missed opportunities (missed.py, HUGINN_FIT_MISSED): synthetic decisions whose outcome is the
    # outside option at a fixed utility; U0M and MISSED exist only when there are some.
    has_missed = any(d.get('missed') for d, _ in recs)
    if has_missed:
        U0M = np.full(Dn, -np.inf)             # the fixed outside utility of a missed opportunity
        MISSED = np.zeros(Dn, dtype=bool)
    CAPID = np.full((Dn, R), ncap, dtype=np.int32)
    XA = np.zeros((Dn, R, len(xcol)), dtype=np.float64)
    COV = np.zeros((Dn, R), dtype=np.float64)          # covered(i), 0 before 0.23.46
    MASK = np.zeros((Dn, R), dtype=bool)
    INHA = np.zeros((Dn, R))
    ITEM = np.zeros((Dn, R), dtype=np.int32)
    SLOTA = np.full((Dn, R), -1, dtype=np.int32)
    UTILA = np.full((Dn, R), np.nan)
    V2 = np.full((Dn, R, 4), np.nan)          # ctx corr potion fav
    LRN = np.zeros((Dn, R, 2))                # the learner features (row_features 'learn', 'learner')
    LMUM = np.full((Dn, R, 2), np.nan)        # the row's logged lm / um (row_features 'learn_live'), NaN when absent
    ELIG = np.zeros((Dn, R))                  # the row's eligible flag (passed the candidate filters)
    CLS = np.full((Dn, R), -1, dtype=np.int32)
    Y = np.full(Dn, -1, dtype=np.int32)
    N = np.zeros((Dn, K))
    IN = np.full((Dn, K), np.nan)             # the logged curve inputs (ctx.in), NaN when absent
    OUT = np.empty(Dn, dtype=object)
    LA = np.zeros(Dn, dtype=np.int32)
    v2ok = np.zeros(Dn, dtype=bool)
    SEG = np.zeros(Dn, dtype=np.int32)
    classes = {}
    meta = []
    for di, (d, rows) in enumerate(recs):
        for k, v in d['C']['need'].items():
            N[di, k] = v
        for k, v in (d['C'].get('in') or {}).items():
            if v is not None:
                IN[di, k] = v
        OUT[di] = d['out']; LA[di] = LI[d['launch']]
        SEG[di] = bisect.bisect_right(cuts, version(d['build']) or (0,))
        syn = bool(d.get('synthetic'))
        if syn:
            W[di] = float(d.get('w', 1.0))
            SYN[di] = True
        if has_missed and d.get('missed'):
            U0M[di] = float(d.get('u0', 0.0))
            MISSED[di] = True
        cands = join_v2(v2, d) if (v2 is not None and d['out'] != 'nothing' and not syn) else None
        v2ok[di] = cands is not None
        for ri, (r, is_ch) in enumerate(rows):
            cid = r[CAP]
            if latest_caps and r[UID] == 0 and r[FORM] in latest:
                cid = latest[r[FORM]]
            CAPID[di, ri] = cid if cid >= 0 else ncap
            for j, v in r[X]:
                if j in xpos:
                    XA[di, ri, xpos[j]] = v
                elif j == COVIX:
                    COV[di, ri] = v
            MASK[di, ri] = True
            on_page = bool(r[FLAGS] & F['shown']) or (is_ch and d['out'] in ('key', 'wheel'))
            # a synthetic decision is a ranking statement over the whole set on theta: no page, no
            # menu cost (kappa gets no gradient from it), no b (b is the character's own, learned
            # from real decisions only; reading it here without its gradient would not be the
            # gradient of the objective). The rows synth.py inserted carry SYN_ROW.
            INHA[di, ri] = 0.0 if (on_page or syn) else 1.0
            if syn:
                BOFF[di, ri] = True
            # a missed opportunity (missed.py) reads no b: its rows add no item, so b's layout is the
            # one without them
            ITEM[di, ri] = items.get(r[FORM], 0) if (has_missed and d.get('missed')) else items.setdefault(r[FORM], len(items))
            if r[FLAGS] & F['shown'] and r[SLOT] >= 0:
                SLOTA[di, ri] = min(r[SLOT], 7)
            if r[UTIL] is not None:
                UTILA[di, ri] = r[UTIL]
            if r[FLAGS] & F['eligible']:
                ELIG[di, ri] = 1.0
            sh = r[SHADOW] if len(r) > SHADOW else None
            if sh is not None and sh[S_LM] is not None and sh[S_UM] is not None:
                LMUM[di, ri] = (sh[S_LM], sh[S_UM])
            c = cands.get(r[FORM]) if cands else None
            if c is not None:
                V2[di, ri] = c[:4]
                CLS[di, ri] = classes.setdefault(c[4], len(classes))
                if r[UTIL] is not None:     # D2: the learner's multiplier, on rows the old engine scored
                    LRN[di, ri, 0] = math.log(max(1.0 + c[V2I['lambda']] * c[V2I['learn']], 1e-6))
            # L1: the learner's own state, from this pick's record or the latest earlier one
            cf = c if c is not None else (
                learner_before(v2, r[FORM], T(d['utc']), d['launch'], d.get('gen', 1), d.get('char'))
                if (v2 is not None and d['out'] != 'nothing' and not syn) else None)
            if cf is not None:
                rc = c[V2I['rec']] if c is not None else 0.0      # recency: only this pick's own
                LRN[di, ri, 1] = math.log(max(1.0 + cf[V2I['lambda']] * (cf[V2I['alpha']] * cf[V2I['est']] + rc), 1e-6))
            if is_ch:
                Y[di] = ri
        meta.append({'launch': d['launch'], 'out': d['out'], 'name': d['name'], 'kind': d['kind'],
                     'ctxkey': d['ctxkey'], 'build': d['build'], 'case': d['case'], 'need_ep': d['ep']['gi'] if d['ep'] else None,
                     'ep_why': ep_why(d)})
        if has_syn:
            meta[-1]['synthetic'] = d.get('synthetic') or None
    REC, rec_names = recent_families(D, [d for d, _ in recs], cols, caps, recency)
    out = dict(CapMat=CapMat, xcol=xcol, CAPID=CAPID, X=XA, COV=COV, MASK=MASK, INHA=INHA, ITEM=ITEM, SLOT=SLOTA, UTIL=UTILA,
               V2=V2, LRN=LRN, LMUM=LMUM, ELIG=ELIG, CLS=CLS, Y=Y, N=N, IN=IN, OUT=OUT, LA=LA, SEG=SEG, REC=REC, v2ok=v2ok, launches=launches, items=items,
               classes=classes, meta=meta, K=K, J=J, needs=needs, cols=cols, R=R,
               segments=segment_names(list(split_at)), recency_names=rec_names)
    if has_syn:
        out.update(W=W, SYN=SYN, BOFF=BOFF)
    if has_missed:
        out.update(U0M=U0M, MISSED=MISSED)
    return out


def ep_why(d):
    """A nothing record's stretch kind: 'lap' (a lapped stretch of a still-open episode,
    0.23.51) or 'end' (the episode expired; every nothing record before 0.23.51); None for
    a pick."""
    if d['out'] != 'nothing':
        return None
    ep = d.get('ep') or {}
    return ep.get('why', 'end')


def lap_tick(d):
    """The lap tick a lapped-stretch nothing record belongs to: (launch, gen, utc). The
    stretches one tick cut are judged on one tick and written with one utc (0.23.51,
    SelectionLogV3); two lap ticks are at least 60 active seconds apart."""
    return (d['launch'], d.get('gen'), d.get('utc'))


def pick_time(d):
    """When the decision was made: a pick's utc less its confirmation delay, a nothing's context utc."""
    if d['out'] == 'nothing':
        return T(d['C']['utc'])
    return T(d['utc']) - dt.timedelta(milliseconds=d.get('confirmMs') or 0)


def recent_families(D, decs, cols, caps, taus):
    """recent_<family> (doc 11 step 2) for each decision of decs: see build(). The previous pick
    is the last usable pick (a context, a chosen row, not simonrim or transient) of the same
    launch and load generation strictly before the decision."""
    if not taus:
        return np.zeros((len(decs), 0)), []
    fams = [r['id'] for r in csv.DictReader(open(EFFECTS_CSV, encoding='utf-8')) if r['level'] == 'family']
    fams += [c for c in cols if c.startswith('kind_')]
    CI = {c: j for j, c in enumerate(cols)}
    famj = [CI[f] for f in fams if f in CI]
    window = max(taus)
    timeline = defaultdict(list)                    # (launch, gen) -> [(t, dec)] in time order
    for d in D['decs']:
        if (d['out'] != 'nothing' and d['list'] != SIMONRIM and d['C'] is not None and d['name'] not in TRANSIENT
                and d['chosen'] is not None and not d.get('synthetic')):     # a synthetic pick was never made
            timeline[(d['launch'], d.get('gen', 1))].append((pick_time(d), d))
    for v in timeline.values():
        v.sort(key=lambda x: x[0])
    times = {k: [t for t, _ in v] for k, v in timeline.items()}
    M = np.zeros((len(decs), len(famj) * len(taus)))
    for i, d in enumerate(decs):
        if d.get('missed'):                         # a missed opportunity reads its need only (missed.py)
            continue
        key = (d['launch'], d.get('gen', 1))
        lst = timeline.get(key)
        if not lst:
            continue
        t = pick_time(d)
        k = bisect.bisect_left(times[key], t) - 1   # the last pick strictly before t
        while k >= 0 and lst[k][1] is d:
            k -= 1
        if k < 0:
            continue
        age = (t - lst[k][0]).total_seconds()
        cid = lst[k][1]['chosen'][CAP]
        if age > window or cid < 0:
            continue
        cap = dict(caps[cid])
        for fi, j in enumerate(famj):
            if cap.get(j, 0) > 0:
                for ti, tau in enumerate(taus):
                    M[i, ti * len(famj) + fi] = math.exp(-age / tau)
    names = [f'recent_{cols[j]}@{tau:g}s' for tau in taus for j in famj]
    keep = M.any(axis=0)
    return M[:, keep], [n for n, k in zip(names, keep) if k]


def subset(S, idx):
    out = dict(S)
    for k in ('CAPID', 'X', 'COV', 'MASK', 'INHA', 'ITEM', 'SLOT', 'UTIL', 'V2', 'LRN', 'LMUM', 'ELIG', 'CLS', 'Y', 'N',
              'IN', 'OUT', 'LA', 'SEG', 'REC', 'v2ok', 'W', 'SYN', 'BOFF', 'U0M', 'MISSED'):
        if k in S:                  # a hand-made dataset (the tests) may lack the v2-derived arrays
            out[k] = S[k][idx]
    out['meta'] = [S['meta'][i] for i in idx]
    return out


# ---------------------------------------------------------------------------
# variants of a (sub)set: each returns a new S and obvious-pair map, S unchanged
# ---------------------------------------------------------------------------
# The needs whose sensor changed meaning at 0.23.41 (README, 'Reading logs written by
# 0.23.41 and later'), plus every target_<family>: split_needs' default. Since 0.23.51 also
# the needs whose data changed then (README, 'Reading logs written before 0.23.51'): the
# persistent needs, whose nothing contexts before the laps were only other needs' onsets
# (a mild, mixed bias), and loadout_two_handed, which read a quarterstaff as two-handed
# before. Split at 0.23.51 (--split-at 0.23.51), their old-segment columns take the old
# sampling instead of the shared ones.
LAP_SPLIT_NEEDS = ('hunger', 'thirst', 'diseased', 'cold', 'warmth_deficit', 'fatigue', 'loadout_two_handed')
BUILD_SPLIT_NEEDS = ('follower_present', 'regen_suppressed', 'darkness', 'enemy_count', 'surrounded',
                     'boss_fight') + LAP_SPLIT_NEEDS


def split_need_names(S, names=None):
    """names, or BUILD_SPLIT_NEEDS and every target_<family>; 'all' = every need."""
    if names == 'all':
        return list(S['needs'])
    if names is None:
        return list(BUILD_SPLIT_NEEDS) + [n for n in S['needs'] if n.startswith('target_')]
    return list(names)


def split_needs(S, obv, names=None):
    """Each named need becomes one column per build segment (S['SEG'], build's split_at): the
    first segment keeps the column, every later one gets a copy '<need>@<segment>' that reads
    the need only in that segment (and the original reads 0 there). Obvious pairs are copied
    to the new columns. A no-op with one segment."""
    nseg = len(S['segments'])
    NI = {n: i for i, n in enumerate(S['needs'])}
    ks = [NI[n] for n in split_need_names(S, names) if n in NI]
    if nseg < 2 or not ks:
        return S, obv
    N = S['N'].copy()
    seg = S['SEG']
    extra, names_out, obv2 = [], [], dict(obv)
    for g in range(1, nseg):
        for k in ks:
            for (kk, j), sg in obv.items():
                if kk == k:
                    obv2[(S['K'] + len(extra), j)] = sg
            extra.append(N[:, k] * (seg == g))
            names_out.append(f"{S['needs'][k]}@{S['segments'][g]}")
    N[:, ks] *= (seg == 0)[:, None]
    out = dict(S)
    out['N'] = np.hstack([N, np.stack(extra, axis=1)])
    out['needs'] = list(S['needs']) + names_out
    out['K'] = S['K'] + len(extra)
    return out, obv2


def with_recency(S, obv):
    """The recent_<family> features (build's REC) appended as needs, so theta pairs them with
    every effect column (no obvious pairs: they start at 0)."""
    out = dict(S)
    out['N'] = np.hstack([S['N'], S['REC']])
    out['needs'] = list(S['needs']) + list(S['recency_names'])
    out['K'] = S['K'] + S['REC'].shape[1]
    return out, obv


def presence_grading(S, obv, strength=False):
    """Doc 11 step 1: an effect column reads 1 where the item has it (presence) instead of its
    grade; with strength, a second block of columns adds (grade - 0.5) where present. The
    obvious pairs stay on the presence columns."""
    out = dict(S)
    C = S['CapMat']
    P = (C > 0).astype(float)
    if strength:
        out['CapMat'] = np.hstack([P, (C - 0.5) * P])
        out['cols'] = list(S['cols']) + [c + '~strength' for c in S['cols']]
        out['J'] = 2 * S['J']
    else:
        out['CapMat'] = P
    return out, obv


VARIANTS = ('split', 'recent', 'presence', 'presence+strength')


def variant(S, obv, which, split_names=None):
    """S and obv with the named VARIANTS applied in order."""
    for w in which:
        if w == 'split':
            S, obv = split_needs(S, obv, split_names)
        elif w == 'recent':
            S, obv = with_recency(S, obv)
        elif w in ('presence', 'presence+strength'):
            S, obv = presence_grading(S, obv, strength=w == 'presence+strength')
        else:
            raise ValueError(f'unknown variant {w!r} (one of {VARIANTS})')
    return S, obv


# ---------------------------------------------------------------------------
# folds: grouped by launch
# ---------------------------------------------------------------------------
KW = ('key', 'wheel')


def launch_folds(S, k=10, seed=1):
    """Grouped K-fold by launch: the fold of every launch (S['launches'] order), so no launch is
    in two folds. Deterministic for a seed: the launches are shuffled by the seed, ordered by
    key/wheel picks, then picks, then decisions (descending; a stable sort, so ties keep the
    shuffled order), and each goes to the fold with the fewest key/wheel picks, then picks,
    then decisions, then the lowest index. k is capped at the launch count (k = launches is
    leave-one-launch-out); every fold gets at least one launch.

    Synthetic decisions (S['SYN'], synth.py) do not count: the folds are dealt over the launches
    with a real decision, from their real decisions only, so they are the folds the real data
    alone gets; a launch with only synthetic decisions (another character's contexts) gets
    fold -1, which every fold trains on and none tests."""
    if 'SYN' in S:
        real = ~S['SYN']
        LAr = S['LA'][real]
        ls = np.unique(LAr)
        R_ = {'launches': [S['launches'][l] for l in ls], 'LA': np.searchsorted(ls, LAr).astype(np.int32),
              'OUT': S['OUT'][real], 'Y': S['Y'][real]}
        fold = np.full(len(S['launches']), -1, dtype=np.int32)
        fold[ls] = launch_folds(R_, k, seed)
        return fold
    L = len(S['launches'])
    k = max(1, min(int(k), L))
    kw = np.bincount(S['LA'][np.isin(S['OUT'], KW)], minlength=L)
    pk = np.bincount(S['LA'][S['Y'] >= 0], minlength=L)
    nd = np.bincount(S['LA'], minlength=L)
    perm = np.random.default_rng(seed).permutation(L)
    order = sorted(perm.tolist(), key=lambda l: (-kw[l], -pk[l], -nd[l]))
    fold = np.full(L, -1, dtype=np.int32)
    load = [(0, 0, 0)] * k
    for l in order:
        f = min(range(k), key=lambda f: (load[f], f))
        fold[l] = f
        load[f] = (load[f][0] + int(kw[l]), load[f][1] + int(pk[l]), load[f][2] + int(nd[l]))
    return fold


# ---------------------------------------------------------------------------
# A*: the old engine's ranking replayed from the logged utilities
# ---------------------------------------------------------------------------
def astar_scores(S):
    """(rank score, ln util): the logged utility (a row without one ranks last) and its log,
    the score the slot code ranks by since R7. A row without a utility reads the lowest
    ln util on its page (else in its choice set, else 0) -- not ln 1e-6, which pulled the
    fitted page temperature from 0.71 to 0.20 (22 of 1422 key/wheel picks, verifier of
    #218) and left A*'s page NLL near uniform."""
    U = S['UTIL']
    miss = np.isnan(U)
    L = np.log(np.maximum(np.where(miss, 1.0, U), 1e-6))
    valid = ~miss & S['MASK']
    page = valid & (S['INHA'] == 0)
    lo_page = np.where(page, L, np.inf).min(axis=1, keepdims=True)
    lo_all = np.where(valid, L, np.inf).min(axis=1, keepdims=True)
    lo = np.where(np.isfinite(lo_page), lo_page, np.where(np.isfinite(lo_all), lo_all, 0.0))
    return np.nan_to_num(U, nan=-1.0), np.where(miss, lo, L)


def page_temperature(S, z, idx, iters=50):
    """beta maximising the within-page log-likelihood of softmax(beta * z) over the key/wheel
    picks among idx whose chosen row is on the page (concave in beta; Newton). Floored at
    1e-3, so the ranking within the page stays z's."""
    syn = S.get('SYN')
    rows = np.array([d for d in idx if S['OUT'][d] in KW and S['Y'][d] >= 0 and S['INHA'][d, S['Y'][d]] == 0
                     and (syn is None or not syn[d])], dtype=int)
    if not len(rows):
        return 1.0
    on = S['MASK'][rows] & (S['INHA'][rows] == 0)
    Z = np.where(on, z[rows], 0.0)
    zy = z[rows, S['Y'][rows]]
    beta = 1.0
    for _ in range(iters):
        a = np.where(on, beta * Z, -np.inf)
        a -= a.max(axis=1, keepdims=True)
        p = np.exp(a); p /= p.sum(axis=1, keepdims=True)
        ez = (p * Z).sum(axis=1)
        g = (zy - ez).sum()
        h = -(p * (Z - ez[:, None]) ** 2).sum()
        if h > -1e-12:
            break
        step = g / h
        beta = max(1e-3, beta - step)
        if abs(step) < 1e-8:
            break
    return float(beta)


def astar_results(S, fold_of_dec):
    """The A* ranking's per-decision metrics on S (metrics_from_scores): hit@k by the logged
    utility; within the page by softmax(beta * ln util) with beta fitted on the other folds'
    key/wheel pages (page_temperature), so its page NLL is a fair yardstick and not the raw
    utilities read as logits. Returns (results, {fold: beta})."""
    rank, z = astar_scores(S)
    sp = np.zeros_like(z)
    betas = {}
    for f in np.unique(fold_of_dec):
        if f < 0:                 # synthetic-only launches (launch_folds): never evaluated
            continue
        te = fold_of_dec == f
        b = page_temperature(S, z, np.where(~te)[0] if (~te).any() else np.where(te)[0])
        sp[te] = b * z[te]
        betas[int(f)] = b
    return metrics_from_scores(S, sp, rank, None), betas


# ---------------------------------------------------------------------------
# the yardstick: model against A* on the same choice sets
# ---------------------------------------------------------------------------
YARDSTICK = {
    'key/wheel hit@8': lambda r: r.get('full_hit8') if r['out'] in KW else None,
    'menu hit@8': lambda r: r.get('full_hit8') if r['out'] == 'menu' else None,
    'all picks hit@8': lambda r: r.get('full_hit8') if r['out'] != 'nothing' else None,
    'page hit@1': lambda r: r.get('page_hit1') if r['out'] in KW else None,
    'page NLL': lambda r: -r['page_logp'] if r['out'] in KW and 'page_logp' in r else None,
}


def boot_mean(by_launch, nboot=2000, seed=2):
    """(mean, 2.5%, 97.5%, n) of the values in {launch: [values]}, launches resampled with
    replacement (each draw: the mean over every value of the drawn launches); None without
    values."""
    ls = [l for l in sorted(by_launch) if by_launch[l]]
    if not ls:
        return None
    sums = np.array([sum(by_launch[l]) for l in ls], dtype=float)
    cnts = np.array([len(by_launch[l]) for l in ls], dtype=float)
    draw = np.random.default_rng(seed).integers(0, len(ls), size=(nboot, len(ls)))
    means = sums[draw].sum(axis=1) / cnts[draw].sum(axis=1)
    return float(sums.sum() / cnts.sum()), float(np.percentile(means, 2.5)), float(np.percentile(means, 97.5)), int(cnts.sum())


def yardstick(res, base, metrics=YARDSTICK, nboot=2000, seed=2, keep=None):
    """{metric: (model mean, base mean, model - base, CI low, CI high, n)} over the decisions
    where both have the metric (res and base aligned by decision; keep: an optional bool mask
    over decisions). The CI is a bootstrap over launches of the paired difference."""
    out = {}
    for name, fn in metrics.items():
        a_sum = b_sum = 0.0
        d_by = defaultdict(list)
        for i, (a, b) in enumerate(zip(res, base)):
            if a is None or b is None or (keep is not None and not keep[i]):
                continue
            va, vb = fn(a), fn(b)
            if va is None or vb is None:
                continue
            a_sum += float(va); b_sum += float(vb)
            d_by[a['launch']].append(float(va) - float(vb))
        d = boot_mean(d_by, nboot, seed)
        if d is not None:
            out[name] = (a_sum / d[3], b_sum / d[3], d[0], d[1], d[2], d[3])
    return out


def yardstick_lines(name, ys, base='A*'):
    """The yardstick as text lines."""
    lines = [f'{name}  vs  {base}',
             f'    {"metric":16} {"model":>7} {base:>7} {"diff":>8}  {"95% CI":>19}  {"n":>5}']
    for m, (ma, mb, d, lo, hi, n) in ys.items():
        lines.append(f'    {m:16} {ma:7.4f} {mb:7.4f} {d:+8.4f}  [{lo:+.4f}, {hi:+.4f}]  {n:5}')
    return lines


def level(res, metric, nboot=2000, seed=2, keep=None):
    """boot_mean of one YARDSTICK metric of one result list on its own (not paired): the
    model's level with its launch-bootstrap interval. None without values."""
    fn = YARDSTICK[metric]
    by = defaultdict(list)
    for i, r in enumerate(res):
        if r is None or (keep is not None and not keep[i]):
            continue
        v = fn(r)
        if v is not None:
            by[r['launch']].append(float(v))
    return boot_mean(by, nboot, seed)


# ---------------------------------------------------------------------------
# R6's offline gate (roadmap R6, the user's criterion of 2026-10-28)
# ---------------------------------------------------------------------------
# On the 95% launch-bootstrap interval of model - A*: menu picks caught (hit@8) ABOVE A*
# (the interval's lower end > 0), and all picks pooled (key + wheel + menu) NOT WORSE
# (its upper end >= 0). Key hit@8 alone is reported, not gated.
GATE = (('menu hit@8', 'lower', '>', 0.0), ('all picks hit@8', 'upper', '>=', 0.0))


def gate(ys):
    """R6's gate on a yardstick (GATE): (verdict, lines). verdict is False when any condition
    fails, else None when a gated metric is missing, else True; lines say why, one per condition."""
    failed = missing = False
    lines = []
    for metric, end, op, bound in GATE:
        if metric not in ys:
            lines.append(f'{metric}: missing, no verdict')
            missing = True
            continue
        _, _, d, lo, hi, n = ys[metric]
        x = lo if end == 'lower' else hi
        ok = x > bound if op == '>' else x >= bound
        lines.append(f'{metric}: diff {d:+.4f}, {end} end {x:+.4f} {op} {bound:g}: {"ok" if ok else "FAILS"}')
        failed |= not ok
    return (False if failed else None if missing else True), lines


def verdict_word(v):
    return {True: 'PASS', False: 'FAIL', None: 'no verdict'}[v]


# ---------------------------------------------------------------------------
# held-out schedules: grouped K-fold by launch, and train-on-past (online)
# ---------------------------------------------------------------------------
def fit_eval(Str, Ste, obv, model_kw, nitems, p0=None, maxiter=300):
    """Fit model_kw on Str (from p0, else the model's init) and evaluate on Ste: (results, p)."""
    M = Model(Str, obvious=obv, nitems=nitems, **model_kw)
    Fm, _ = row_features(Str, M.feat_spec)
    p, _, _ = lbfgs(M.objective(Str, Fm), M.init() if p0 is None else p0, maxiter=maxiter,
                    bounds=M.box())
    M2 = Model(Ste, obvious=obv, nitems=nitems, **model_kw)
    return evaluate(M2, Ste, p), p


def split_spec(spec):
    """A cv.py spec dict -> (Model keyword arguments, variants, latest caps?)."""
    spec = dict(spec)
    latest = spec.pop('_latest', False)
    which = spec.pop('_with', [])
    return spec, which, latest


def cv_results(S, obv, spec, FOLD, split_names=None, maxiter=300):
    """Grouped K-fold held-out results of one spec (cv.py): one entry per decision of S; a fold
    with no picks held out is not fitted and its decisions carry stubs (no metrics)."""
    model_kw, which, _ = split_spec(spec)
    res = [None] * len(S['Y'])
    syn = S.get('SYN')
    for f in np.unique(FOLD):
        if f < 0:                 # synthetic-only launches (launch_folds): trained on by every fold
            continue
        te = np.where(FOLD == f)[0]
        if syn is not None:       # synthetic decisions are trained on, never held out
            te = te[~syn[te]]
        tr = np.where(FOLD != f)[0]
        if not (S['Y'][te] >= 0).any() or not len(tr):
            continue
        Str, ov = variant(subset(S, tr), obv, which, split_names)
        Ste, _ = variant(subset(S, te), obv, which, split_names)
        r, _ = fit_eval(Str, Ste, ov, model_kw, len(S['items']), maxiter=maxiter)
        for i, x in zip(te, r):
            res[i] = x
    return [r if r is not None else {'launch': S['LA'][i], 'out': S['OUT'][i], 'logp': None} for i, r in enumerate(res)]


def online_chunks(S, every=5, min_train=150):
    """The train-on-past schedule (the honest yardstick): yields (train, test) index arrays.

    Decisions are taken in log order -- build() sorts them by (launch, seq), and launch ids
    (UTC 'YYYYMMDD-HHMMSS') sort chronologically, so the order is the order the game wrote
    them, i.e. what was known when. A launch is evaluated only when the earlier launches hold at
    least min_train picks (and at least one); within it the decisions are cut into consecutive chunks of `every`
    picks (a chunk ends at its every-th pick; the last may be shorter), each tested by a fit on
    every earlier launch plus the decisions of this launch before the chunk. Decisions of a
    launch below min_train are never tested but enter the later training sets.

    Synthetic decisions (S['SYN'], synth.py) enter the training sets like the others of their
    launch but are never tested and never count as picks (min_train, the chunks' `every`): the
    test chunks are the ones the real decisions alone give, and a chunk is yielded only when it
    holds a real decision."""
    LA = np.asarray(S['LA'])
    if len(LA) and (np.diff(LA) < 0).any():
        raise ValueError('online_chunks: decisions are not in launch order (build() sorts them)')
    pick = np.asarray(S['Y']) >= 0
    syn = S.get('SYN')
    if syn is not None:
        pick = pick & ~syn
    every = max(1, int(every))
    for L in range(len(S['launches'])):
        idxL = np.where(LA == L)[0]
        if not len(idxL):
            continue
        past = np.where(LA < L)[0]
        if pick[past].sum() < max(1, min_train):        # never a fit on no picks
            continue
        start = 0
        while start < len(idxL):
            end, n = start, 0
            while end < len(idxL) and n < every:
                n += int(pick[idxL[end]])
                end += 1
            te = idxL[start:end]
            if syn is not None:
                te = te[~syn[te]]
                if not len(te):
                    start = end
                    continue
            yield np.concatenate([past, idxL[:start]]), te
            start = end


def online_results(S, obv, spec, every=5, min_train=150, split_names=None, maxiter=300, progress=None):
    """The online replay of one spec over online_chunks: one refit per chunk, warm-started from
    the previous chunk's fit (itself fitted on strictly earlier decisions). Returns (results,
    fits): results aligned with S, None for a decision never tested."""
    model_kw, which, _ = split_spec(spec)
    res = [None] * len(S['Y'])
    p, fits = None, 0
    for tr, te in online_chunks(S, every, min_train):
        Str, ov = variant(subset(S, tr), obv, which, split_names)
        Ste, _ = variant(subset(S, te), obv, which, split_names)
        r, p = fit_eval(Str, Ste, ov, model_kw, len(S['items']), p0=p, maxiter=maxiter)
        for i, x in zip(te, r):
            res[i] = x
        fits += 1
        if progress:
            progress(fits, int(S['LA'][te[0]]))
    return res, fits


def astar_online(S, every=5, min_train=150):
    """A* on the online schedule: the same ranking (hit@k does not depend on the schedule), its
    page temperature fitted on each chunk's training decisions only. None where not tested."""
    rank, z = astar_scores(S)
    sp = np.zeros_like(z)
    tested = np.zeros(len(S['Y']), dtype=bool)
    for tr, te in online_chunks(S, every, min_train):
        sp[te] = page_temperature(S, z, tr) * z[te]
        tested[te] = True
    res = metrics_from_scores(S, sp, rank, None)
    return [r if tested[i] else None for i, r in enumerate(res)]


# ---------------------------------------------------------------------------
# row features for baselines
# ---------------------------------------------------------------------------
def row_features(S, spec):
    """spec: list of names among 'astar', 'learn', 'learn_live', 'mults', 'learner', 'ctx',
    'cheap', 'pos'.

    The old score's components (the R8 component test, 2026-10-29; read from the v2 log):
      learn    (D2) 'ln learn mult': ln(1 + lambda(alpha) learningScore), the old learner's
               multiplier in the utility, on the rows the old engine scored (passed its floors)
               of a pick whose v2 record joins, else 0; and 'util missing', the not-scored flag.
               Engine A's reading, from `util`: the old floors set it whichever engine was
               live (from 0.24.17 the D2 shadow runs them under engine B too).
      learn_live (0.24.19) the same two columns as the live score read them: the v3 row's
               `lm` / `um` (logged from 0.23.56). Under engine B (the D2 switch off, the
               default from 0.24.17) they are 0 / 1 on every row, whatever the floors kept;
               under A, learn's values. A row logged before 0.23.56 has none and reads as
               'learn'. A fit of B reads this, not 'learn' (README, 'Logs from 0.24.17 on').
               No row needs telling apart by engine: lm / um are what the live score read.
      mults    (D5, with learn) 'ln fav', 'ln corr', 'ln potion': the other multipliers, same rows.
      learner  (L1, no old scorer) 'ln learner': ln(1 + lambda(alpha) (alpha est + rec)), the
               learner's own per-item state (the old learner's estimate and confidence and
               its recency; no prior, no UCB), from the pick's v2 record or else the
               latest earlier one that holds the item (learner_before); and 'eligible', the row's
               eligible flag."""
    feats = []
    names = []
    U = S['UTIL']; V = S['V2']
    if 'astar' in spec:
        miss = np.isnan(U)
        feats += [np.where(miss, 0.0, np.log(np.maximum(np.nan_to_num(U, nan=1.0), 1e-6))), miss.astype(float)]
        names += ['ln util', 'util missing']
    if 'learn' in spec:
        feats += [S['LRN'][..., 0], np.isnan(U).astype(float)]
        names += ['ln learn mult', 'util missing']
    if 'learn_live' in spec:
        LM, UM = S['LMUM'][..., 0], S['LMUM'][..., 1]
        feats += [np.where(np.isnan(LM), S['LRN'][..., 0], LM), np.where(np.isnan(UM), np.isnan(U), UM).astype(float)]
        names += ['ln learn mult', 'util missing']
    if 'mults' in spec:
        ok = ~np.isnan(V[..., 0]) & ~np.isnan(U)
        for i, n in ((3, 'fav'), (1, 'corr'), (2, 'potion')):
            feats.append(np.where(ok, np.log(np.maximum(np.nan_to_num(V[..., i], nan=1.0), 1e-6)), 0.0))
            names.append('ln ' + n)
    if 'learner' in spec:
        feats += [S['LRN'][..., 1], S['ELIG']]
        names += ['ln learner', 'eligible']
    if 'ctx' in spec:
        miss = np.isnan(V[..., 0])
        for i, n in enumerate(['ctx', 'corr', 'potion', 'fav']):
            feats.append(np.where(miss, 0.0, np.log(np.maximum(np.nan_to_num(V[..., i], nan=1.0), 1e-6))))
            names.append('ln ' + n)
        feats.append(miss.astype(float)); names.append('ctx missing')
    if 'cheap' in spec:
        miss = np.isnan(V[..., 0])
        ctx = np.nan_to_num(V[..., 0], nan=0.0)
        inv = {v: k for k, v in S['classes'].items()}
        for c in range(len(S['classes'])):
            feats.append(np.where(S['CLS'] == c, ctx, 0.0)); names.append('ctx x ' + inv[c])
        feats.append(miss.astype(float)); names.append('ctx missing')
    if 'pos' in spec:
        for s in range(8):
            feats.append((S['SLOT'] == s).astype(float)); names.append(f'slot {s}')
    if not feats:
        return None, []
    return np.stack(feats, axis=-1), names


# ---------------------------------------------------------------------------
# model
# ---------------------------------------------------------------------------
class Model:
    def __init__(self, S, theta=True, item=True, kappa=True, outside=True, feat_spec=(), T0=1.0,
                 sig_obv=1.0, sig_dense=0.3, sig_b=0.5, sig_u=1.0, sig_w=10.0, bias_need=False, obvious=None,
                 nitems=None, theta_fixed=None, bounds=None):
        """theta_fixed: an optional bool mask (needs x columns, without the bias need) of theta
        weights held at their prior centre theta0: their gradient is zeroed, so a fit started from
        init() (or from a p that holds them at theta0) never moves them (curve.py).

        0.24.44, the need scope (scope_reach): a scoped need's weights off its obvious pairs
        are not read by the score (self.reach masks theta in scores, as core/ChoiceScore.h
        skips them) and not learned (they join self.fixed, at theta0 = 0), whatever p holds
        there, so a p built from a bootstrap that carries them scores as the game does.

        bounds (2026-12-06): the weight bounds of bounds.csv (bounds_on: None = HUGINN_FIT_BOUNDS,
        auto = on with synthetic decisions merged). When some rule applies to a weight of S:
        self.lo / self.hi (K x J), theta0 clipped into them, a pinned weight (lower == upper)
        joins self.fixed at the bound with an obvious pair's prior withdrawn (sd sigma_dense), and
        box() gives lbfgs the bounds over p. Else self.lo is None and nothing differs."""
        self.theta, self.item, self.kappa, self.outside = theta, item, kappa, outside
        self.feat_spec = list(feat_spec)
        self.K = S['K'] + (1 if bias_need else 0); self.J = S['J']
        self.bias_need = bias_need
        self.nitems = nitems if nitems is not None else len(S['items'])
        self.T0, self.sig_obv, self.sig_dense, self.sig_b, self.sig_u, self.sig_w = T0, sig_obv, sig_dense, sig_b, sig_u, sig_w
        self.theta0 = np.zeros((self.K, self.J)); self.sig = np.full((self.K, self.J), sig_dense)
        for (k, j), sgn in (obvious or {}).items():
            self.theta0[k, j] = sgn * T0; self.sig[k, j] = sig_obv
        self.fixed = None
        if theta_fixed is not None:
            self.fixed = np.zeros((self.K, self.J), dtype=bool)
            self.fixed[:theta_fixed.shape[0], :theta_fixed.shape[1]] = theta_fixed
        self.reach = None
        if 'needs' in S and 'cols' in S:
            self.reach = scope_reach(S['needs'], S['cols'], self.K, self.J)
        if self.reach is not None:
            self.theta0[~self.reach] = 0.0
            self.fixed = ~self.reach if self.fixed is None else (self.fixed | ~self.reach)
        self.lo = self.hi = None
        self.bound_rules = bounds_on(S, bounds) if theta and 'needs' in S and 'cols' in S else None
        if self.bound_rules is not None:
            # rows: S's needs (split copies; the recent_<family> rows are never bounded), then the bias need
            lo, hi = theta_bounds(list(S['needs'])[:S['K']], S['cols'], self.bound_rules, self.K, self.J)
            if np.isfinite(lo).any() or np.isfinite(hi).any():
                pinned = lo == hi
                self.sig[pinned] = sig_dense             # a pinned obvious pair is withdrawn
                self.theta0 = np.clip(self.theta0, lo, hi)
                self.fixed = pinned if self.fixed is None else (self.fixed | pinned)
                self.lo, self.hi = lo, hi
        F_, self.fnames = row_features(S, self.feat_spec)
        self.nf = len(self.fnames)
        # layout
        self.sizes = [('theta', self.K * self.J if theta else 0), ('b', self.nitems if item else 0),
                      ('kappa', 1 if kappa else 0), ('uout', self.K + 1 if outside else 0), ('w', self.nf)]
        self.off = {}
        o = 0
        for n, s in self.sizes:
            self.off[n] = (o, o + s); o += s
        self.P = o

    def init(self):
        p = np.zeros(self.P)
        if self.theta:
            a, b = self.off['theta']; p[a:b] = self.theta0.ravel()
        if self.kappa:
            p[self.off['kappa'][0]] = 3.0
        if self.outside:
            a, b = self.off['uout']; p[b - 1] = 0.0
        return p

    def box(self):
        """(lb, ub) over p for lbfgs(bounds=...), or None when no bound applies (then lbfgs runs
        its unbounded code, bit-identical to the fit before the bounds). Every held theta weight
        (self.fixed: pinned, scoped or held) is boxed at its theta0, so a warm start that holds
        it elsewhere is put back; the other parameters are free."""
        if self.lo is None:
            return None
        lb, ub = np.full(self.P, -np.inf), np.full(self.P, np.inf)
        a, b = self.off['theta']
        lb[a:b] = np.where(self.fixed, self.theta0, self.lo).ravel()
        ub[a:b] = np.where(self.fixed, self.theta0, self.hi).ravel()
        return lb, ub

    def free(self):
        """Bool over p: the parameters a fit moves (all but the held theta weights)."""
        out = np.ones(self.P, dtype=bool)
        if self.theta and self.fixed is not None:
            a, b = self.off['theta']
            out[a:b] = ~self.fixed.ravel()
        return out

    def bounds_summary(self, p=None, tol=1e-9):
        """For the export's source and the reports: the table, the weights it pins and bounds,
        and (given p) how many bounded weights sit on their lower bound. None without bounds."""
        if self.lo is None:
            return None
        pinned = self.lo == self.hi
        lower = np.isfinite(self.lo) & ~pinned
        out = {'table': 'tools/fit/bounds.csv', 'rules': len(self.bound_rules),
               'pinned': int(pinned.sum()), 'lower_bounded': int(lower.sum())}
        if p is not None:
            th = self.unpack(p)['theta']
            out['at_lower'] = int((lower & (th <= self.lo + tol)).sum())
            out['min_bounded'] = float(th[lower].min()) if lower.any() else None
        return out

    def unpack(self, p):
        g = lambda n: p[self.off[n][0]:self.off[n][1]]
        return {'theta': g('theta').reshape(self.K, self.J) if self.theta else None, 'b': g('b') if self.item else None,
                'kappa': g('kappa')[0] if self.kappa else 0.0, 'uout': g('uout') if self.outside else None, 'w': g('w')}

    def hand_part(self, S):
        """(NH, NR) for S, or None: NH = the need matrix with every row but the hand needs' at 0
        (D x K, as Nmat), NR = the rows (D x R) whose cap is a narcotic. A narcotic's score is
        the full one minus NH Theta a (0.24.69, hand_needs). Cached per S."""
        c = getattr(self, '_hand_cache', None)
        if c is not None and c[0] is S:
            return c[1]
        out = None
        hand = hand_rows(S['needs'], self.K) if 'needs' in S else None
        narc = narcotic_caps(S) if hand is not None else None
        if narc is not None:
            NR = narc[S['CAPID']]
            if NR.any():
                out = (np.where(hand[None, :], self.Nmat(S), 0.0), NR)
        self._hand_cache = (S, out)
        return out

    def theta_read(self, theta):
        """theta as the score reads it: a scoped need's weights off its obvious pairs at 0
        (scope_reach; core/NeedScope.h). What export.py writes, too."""
        return theta if self.reach is None else np.where(self.reach, theta, 0.0)

    def Nmat(self, S):
        return np.hstack([S['N'], np.ones((len(S['N']), 1))]) if self.bias_need else S['N']

    def scores(self, S, p, Fm=None):
        """Row item scores (no kappa), the logits with kappa, and the outside logit."""
        q = self.unpack(p)
        Dn, R = S['CAPID'].shape
        s = np.zeros((Dn, R))
        N = self.Nmat(S)
        if self.theta:
            th = self.theta_read(q['theta'])
            NT = N @ th                                        # D x J
            Wcap = NT @ S['CapMat'].T                          # D x ncap+1
            s += np.take_along_axis(Wcap, S['CAPID'], axis=1)
            s += np.einsum('drx,dx->dr', S['X'], NT[:, S['xcol']])
            hp = self.hand_part(S)
            if hp is not None:                                 # 0.24.69: a narcotic reads no hand need
                NH, NR = hp
                NTH = NH @ th
                sH = np.take_along_axis(NTH @ S['CapMat'].T, S['CAPID'], axis=1)
                sH += np.einsum('drx,dx->dr', S['X'], NTH[:, S['xcol']])
                s -= np.where(NR, sH, 0.0)
        if self.item:
            if 'BOFF' in S:       # a row of a synthetic decision (synth.py) reads no b
                s += np.where(S['BOFF'], 0.0, q['b'][np.minimum(S['ITEM'], self.nitems - 1)] * (S['ITEM'] < self.nitems))
            else:
                s += q['b'][np.minimum(S['ITEM'], self.nitems - 1)] * (S['ITEM'] < self.nitems)
        if self.nf:
            s += Fm @ q['w']
        logit = s - q['kappa'] * S['INHA']
        logit = np.where(S['MASK'], logit, -np.inf)
        if self.outside:
            u0 = N @ q['uout'][:-1] + q['uout'][-1]
            if 'SYN' in S:        # a synthetic decision is a pick by construction: no outside option
                u0 = np.where(S['SYN'], -np.inf, u0)
        else:
            u0 = np.full(Dn, -np.inf)
        if 'U0M' in S:            # a missed opportunity (missed.py): the outside option at its fixed utility
            u0 = np.where(S['MISSED'], S['U0M'], u0)
        return s, logit, u0

    def loss(self, S, p, Fm=None, prior=True):
        if 'MISSED' in S and S['MISSED'].any():
            return self._loss_with_missed(S, p, Fm, prior)
        q = self.unpack(p)
        s, logit, u0 = self.scores(S, p, Fm)
        Dn, R = logit.shape
        full = np.concatenate([logit, u0[:, None]], axis=1)
        m = full.max(axis=1, keepdims=True)
        e = np.exp(full - m)
        Z = e.sum(axis=1, keepdims=True)
        P = e / Z
        y = np.where(S['Y'] >= 0, S['Y'], R)
        logp = (full[np.arange(Dn), y] - m[:, 0] - np.log(Z[:, 0]))
        Wd = S.get('W')                                     # per-decision weights (synth.py); absent = 1
        f = -logp.sum() if Wd is None else -(Wd * logp).sum()
        G = P.copy(); G[np.arange(Dn), y] -= 1.0            # dF/dlogit
        if Wd is not None:
            G *= Wd[:, None]
        Gr = G[:, :R]; Go = G[:, R]
        if 'U0M' in S:                                      # a missed opportunity's u0 is fixed: no gradient
            Go = np.where(S['MISSED'], 0.0, Go)
        grad = np.zeros(self.P)
        N = self.Nmat(S)
        if self.theta:
            ncap = S['CapMat'].shape[0]
            flat = (np.arange(Dn)[:, None] * ncap + S['CAPID']).ravel()
            Gcap = np.bincount(flat, weights=Gr.ravel(), minlength=Dn * ncap).reshape(Dn, ncap)
            E = Gcap @ S['CapMat']                              # D x J
            E[:, S['xcol']] += np.einsum('drx,dr->dx', S['X'], Gr)
            gT = N.T @ E
            hp = self.hand_part(S)
            if hp is not None:                                  # 0.24.69: a narcotic's rows, off the hand needs
                NH, NR = hp
                GrN = np.where(NR, Gr, 0.0)
                GcapN = np.bincount(flat, weights=GrN.ravel(), minlength=Dn * ncap).reshape(Dn, ncap)
                EN = GcapN @ S['CapMat']
                EN[:, S['xcol']] += np.einsum('drx,dr->dx', S['X'], GrN)
                gT -= NH.T @ EN
            if self.fixed is not None:
                gT[self.fixed] = 0.0
            a, b = self.off['theta']; grad[a:b] = gT.ravel()
        if self.item:
            a, b = self.off['b']
            # b learns from real decisions only: a synthetic one (synth.py) reads no b (BOFF)
            Gb = Gr if 'BOFF' not in S else np.where(S['BOFF'], 0.0, Gr)
            grad[a:b] = np.bincount(S['ITEM'].ravel(), weights=Gb.ravel(), minlength=self.nitems)[:self.nitems]
        if self.kappa:
            grad[self.off['kappa'][0]] = -(Gr * S['INHA']).sum()
        if self.outside:
            a, b = self.off['uout']
            grad[a:b - 1] = N.T @ Go; grad[b - 1] = Go.sum()
        if self.nf:
            a, b = self.off['w']; grad[a:b] = np.einsum('drf,dr->f', Fm, Gr)
        if prior:
            f = self._add_prior(p, f, grad)
        return f, grad, logp, P

    def _add_prior(self, p, f, grad):
        """The priors' negative log density added to f (returned) and its gradient to grad (in place)."""
        if self.theta:
            a, b = self.off['theta']
            dlt = (p[a:b] - self.theta0.ravel()); s2 = self.sig.ravel() ** 2
            if self.fixed is not None:
                dlt = np.where(self.fixed.ravel(), 0.0, dlt)
            f += 0.5 * (dlt ** 2 / s2).sum(); grad[a:b] += dlt / s2
        if self.item:
            a, b = self.off['b']
            f += 0.5 * (p[a:b] ** 2).sum() / self.sig_b ** 2; grad[a:b] += p[a:b] / self.sig_b ** 2
        if self.outside:
            a, b = self.off['uout']
            f += 0.5 * (p[a:b - 1] ** 2).sum() / self.sig_u ** 2; grad[a:b - 1] += p[a:b - 1] / self.sig_u ** 2
            f += 0.5 * p[b - 1] ** 2 / 100.0; grad[b - 1] += p[b - 1] / 100.0
        if self.kappa:
            i = self.off['kappa'][0]; f += 0.5 * p[i] ** 2 / 100.0; grad[i] += p[i] / 100.0
        if self.nf:
            a, b = self.off['w']; f += 0.5 * (p[a:b] ** 2).sum() / self.sig_w ** 2; grad[a:b] += p[a:b] / self.sig_w ** 2
        return f

    def objective(self, S, Fm=None):
        """p -> (f, grad) of loss(S, p, Fm) with the priors: what the fits hand lbfgs. On the GPU
        (DeviceLoss) when HUGINN_FIT_GPU asks for it and S holds no missed opportunity (missed.py's
        path stays on the host); else loss itself, unchanged."""
        cp = gpu_module()
        if cp is None or ('MISSED' in S and np.asarray(S['MISSED']).any()):
            return lambda p: self.loss(S, p, Fm)[:2]
        return DeviceLoss(cp, self, S, Fm)

    # -- missed opportunities (missed.py) --------------------------------------------------------
    # A missed opportunity reads theta only: its rows' scores are the need term n^T Theta a_i (no b,
    # no menu cost, no row features), against the outside option at its fixed utility U0M. The
    # other decisions are fitted by the code above on S without them (subset), so their part of
    # the loss is computed exactly as in a fit without missed opportunities; the missed ones go
    # through a compact path (their few rows, not the dataset's R columns and every cap).
    def _missed_split(self, S):
        c = getattr(self, '_missed_cache', None)
        if c is not None and c[0] is S:
            return c[1]
        miss = np.asarray(S['MISSED'])
        ridx = np.where(~miss)[0]
        midx = np.where(miss)[0]
        Sreal = subset(S, ridx)
        mask = S['MASK'][midx]
        dec, row = np.nonzero(mask)                         # row-major: each decision's rows contiguous
        A = S['CapMat'][S['CAPID'][midx][dec, row]].copy()  # rows x J: cap(i)
        Xr = S['X'][midx][dec, row]                         # rows x cross
        for x, j in enumerate(S['xcol']):
            A[:, j] += Xr[:, x]                             # the cross-features scale their columns
        Nm = S['N'][midx]
        if self.bias_need:
            Nm = np.hstack([Nm, np.zeros((len(midx), 1))])  # no bias: the need alone
        starts = np.searchsorted(dec, np.arange(len(midx)))
        if len(midx) and (np.diff(np.append(starts, len(dec))) <= 0).any():
            raise ValueError('a missed opportunity without a row')
        data = {'ridx': ridx, 'midx': midx, 'S': Sreal, 'A': A, 'dec': dec, 'starts': starts, 'N': Nm,
                'W': S['W'][midx] if 'W' in S else np.ones(len(midx)), 'U0': S['U0M'][midx], 'NH': None}
        hand = hand_rows(S['needs'], self.K) if 'needs' in S else None
        narc = narcotic_caps(S) if hand is not None else None
        if narc is not None:                                # 0.24.69: a narcotic's rows read no hand need
            nr = narc[S['CAPID'][midx][dec, row]]
            if nr.any():
                data['NH'] = np.where(hand[None, :], Nm, 0.0)
                data['NR'] = nr
        self._missed_cache = (S, data)
        return data

    def _missed_part(self, c, p):
        """(f, d f / d theta (K x J), logp per missed decision) of the missed opportunities."""
        th = self.theta_read(self.unpack(p)['theta'])
        NT = c['N'] @ th                                    # Dm x J
        dec, st = c['dec'], c['starts']
        s = np.einsum('rj,rj->r', NT[dec], c['A'])
        if c['NH'] is not None:                             # 0.24.69 (hand_part)
            s -= np.where(c['NR'], np.einsum('rj,rj->r', (c['NH'] @ th)[dec], c['A']), 0.0)
        m = np.maximum(np.maximum.reduceat(s, st), c['U0'])
        e = np.exp(s - m[dec])
        Z = np.add.reduceat(e, st) + np.exp(c['U0'] - m)
        logp = c['U0'] - m - np.log(Z)
        f = -(c['W'] * logp).sum()
        G = (c['W'] / Z)[dec] * e                           # d f / d s_row (the outcome is the outside option)
        E = np.add.reduceat(G[:, None] * c['A'], st, axis=0)
        gT = c['N'].T @ E
        if c['NH'] is not None:
            EN = np.add.reduceat(np.where(c['NR'], G, 0.0)[:, None] * c['A'], st, axis=0)
            gT -= c['NH'].T @ EN
        return f, gT, logp

    def _loss_with_missed(self, S, p, Fm=None, prior=True):
        c = self._missed_split(S)
        Fr = Fm[c['ridx']] if Fm is not None else None
        f, grad, logp_r, P_r = self.loss(c['S'], p, Fr, prior)
        Dn = len(S['Y'])
        logp = np.zeros(Dn); logp[c['ridx']] = logp_r
        P = np.zeros((Dn, P_r.shape[1])); P[c['ridx']] = P_r
        if self.theta:
            fm, gT, logp_m = self._missed_part(c, p)
            if self.fixed is not None:
                gT = np.where(self.fixed, 0.0, gT)
            a, b = self.off['theta']
            f += fm; grad[a:b] += gT.ravel()
            logp[c['midx']] = logp_m
        return f, grad, logp, P

    def info(self, S, p, Fm=None):
        """P4: per-weight information sum_d Var_p(x_kj) over the choice set and the outside option.
        Missed opportunities (missed.py) are left out."""
        if 'MISSED' in S and S['MISSED'].any():
            keep = np.where(~S['MISSED'])[0]
            return self.info(subset(S, keep), p, Fm[keep] if Fm is not None else None)
        _, _, _, P = self.loss(S, p, Fm, prior=False)
        Dn, R1 = P.shape; R = R1 - 1
        ncap = S['CapMat'].shape[0]
        flat = (np.arange(Dn)[:, None] * ncap + S['CAPID']).ravel()
        Pc = np.bincount(flat, weights=P[:, :R].ravel(), minlength=Dn * ncap).reshape(Dn, ncap)
        Ec = Pc @ S['CapMat']; Ec2 = Pc @ (S['CapMat'] ** 2)
        Ex = np.einsum('drx,dr->dx', S['X'], P[:, :R]); Ex2 = np.einsum('drx,dr->dx', S['X'] ** 2, P[:, :R])
        Ec[:, S['xcol']] += Ex; Ec2[:, S['xcol']] += Ex2
        V = np.maximum(Ec2 - Ec ** 2, 0)
        N = self.Nmat(S)
        hp = self.hand_part(S)
        if hp is not None:
            # 0.24.69: a hand need's row reads a narcotic's attributes as 0, so its information
            # is the variance with those rows at 0 (hand_part)
            NH, NR = hp
            PH = np.where(NR, P[:, :R], 0.0)
            PcN = np.bincount(flat, weights=PH.ravel(), minlength=Dn * ncap).reshape(Dn, ncap)
            EcH = (Pc - PcN) @ S['CapMat']; Ec2H = (Pc - PcN) @ (S['CapMat'] ** 2)
            PnH = P[:, :R] - PH
            EcH[:, S['xcol']] += np.einsum('drx,dr->dx', S['X'], PnH)
            Ec2H[:, S['xcol']] += np.einsum('drx,dr->dx', S['X'] ** 2, PnH)
            VH = np.maximum(Ec2H - EcH ** 2, 0)
            Nn = N - NH
            wd = np.ones(Dn) if 'W' not in S else S['W']
            I = ((Nn ** 2) * wd[:, None]).T @ V + ((NH ** 2) * wd[:, None]).T @ VH
            return I if self.reach is None else np.where(self.reach, I, 0.0)
        I = (N ** 2).T @ V if 'W' not in S else ((N ** 2) * S['W'][:, None]).T @ V
        # 0.24.44: a weight the score does not read carries no information
        return I if self.reach is None else np.where(self.reach, I, 0.0)


# ---------------------------------------------------------------------------
# GPU (2026-12-11): the loss's data term through CuPy, for the fits (Model.objective)
# ---------------------------------------------------------------------------
def gpu_mode():
    """HUGINN_FIT_GPU: off (the default), on (CuPy required: an error without it) or auto (CuPy
    when it imports and finds a device, else the host)."""
    v = os.environ.get('HUGINN_FIT_GPU', 'off').strip().lower()
    if v not in ('off', 'on', 'auto'):
        raise ValueError(f'HUGINN_FIT_GPU={v!r}: off, on or auto')
    return v


_CUPY = None


def gpu_module():
    """The cupy module when HUGINN_FIT_GPU asks for it and it works, else None."""
    global _CUPY
    mode = gpu_mode()
    if mode == 'off':
        return None
    if _CUPY is None:
        try:
            import cupy
            if cupy.cuda.runtime.getDeviceCount() < 1:
                raise RuntimeError('no CUDA device')
            _CUPY = cupy
        except Exception as e:      # ImportError, a CUDA error
            if mode == 'on':
                raise RuntimeError(f'HUGINN_FIT_GPU=on but CuPy cannot run: {e}') from e
            _CUPY = False
    return _CUPY or None


# Fixed-order sums (one thread per output, its terms added in index order), so a call gives the
# same bits every time (cupy.bincount adds with atomics: its order, and so its last bits, vary).
_DEVICE_KERNELS = r"""
extern "C" __global__
void cap_scores(const double* NT, const long long* capid, const double* capmat, double* out,
                long long Dn, long long R, long long J) {
    // out[d, r] = sum_j NT[d, j] capmat[capid[d, r], j]: the n^T Theta c_i term of every row
    long long t = (long long)blockDim.x * blockIdx.x + threadIdx.x;
    if (t >= Dn * R) return;
    const double* nt = NT + (t / R) * J;
    const double* c = capmat + capid[t] * J;
    double acc = 0.0;
    for (long long j = 0; j < J; ++j) acc += nt[j] * c[j];
    out[t] = acc;
}
extern "C" __global__
void cap_grad(const double* G, long long ldg, const long long* capid, const double* capmat,
              double* E, long long Dn, long long R, long long J) {
    // E[d, j] = sum_r G[d, r] capmat[capid[d, r], j]: dF/dlogit pulled back to the columns
    long long t = (long long)blockDim.x * blockIdx.x + threadIdx.x;
    if (t >= Dn * J) return;
    long long d = t / J, j = t % J;
    const double* g = G + d * ldg;
    const long long* c = capid + d * R;
    double acc = 0.0;
    for (long long r = 0; r < R; ++r) acc += g[r] * capmat[c[r] * J + j];
    E[t] = acc;
}
extern "C" __global__
void segment_sum(const double* v, const long long* idx, const long long* starts, double* out) {
    // out[i] = sum of v[idx[k]] for k in [starts[i], starts[i + 1]): b's gradient per item. One
    // block of 256 threads per item: thread t adds k = start + t, + 256, ... in order, then a
    // fixed tree adds the 256 partial sums (the same order on every call).
    __shared__ double part[256];
    long long i = blockIdx.x;
    double acc = 0.0;
    for (long long k = starts[i] + threadIdx.x; k < starts[i + 1]; k += 256) acc += v[idx[k]];
    part[threadIdx.x] = acc;
    __syncthreads();
    for (int h = 128; h > 0; h >>= 1) {
        if (threadIdx.x < h) part[threadIdx.x] += part[threadIdx.x + h];
        __syncthreads();
    }
    if (threadIdx.x == 0) out[i] = part[0];
}
"""
_DEVICE_MODULES = {}


def _device_kernels(cp):
    if cp not in _DEVICE_MODULES:
        mod = cp.RawModule(code=_DEVICE_KERNELS)
        _DEVICE_MODULES[cp] = {k: mod.get_function(k) for k in ('cap_scores', 'cap_grad', 'segment_sum')}
    return _DEVICE_MODULES[cp]


class DeviceLoss:
    """Model.loss(S, p, Fm)[:2] (with the priors) with its data term on the GPU: S's arrays are
    copied to the device once, each call sends p's blocks and brings back f and the gradient. The
    same arithmetic as Model.scores and Model.loss in float64, term for term; the sums run in
    another order (to rounding: 1e-13 relative at most on the 2026-12-11 data), but in a fixed one, so a
    call is deterministic (_DEVICE_KERNELS). The priors are added on the host by
    Model._add_prior. Not for an S holding missed opportunities (Model.objective keeps those on
    the host)."""
    BLOCK = 256

    def __init__(self, cp, M, S, Fm=None):
        self.cp, self.M = cp, M
        self.k = _device_kernels(cp)
        a = cp.asarray
        Dn, R = S['CAPID'].shape
        self.Dn, self.R = Dn, R
        self.N = a(M.Nmat(S))
        self.y = a(np.where(S['Y'] >= 0, S['Y'], R))
        self.ar = cp.arange(Dn)
        self.W = a(S['W']) if 'W' in S else None
        self.mask = a(S['MASK'])
        self.inha = a(S['INHA'])
        self.syn = a(S['SYN']) if (M.outside and 'SYN' in S) else None
        if M.theta:
            self.J = S['CapMat'].shape[1]
            self.capid = a(np.ascontiguousarray(S['CAPID'], dtype=np.int64))
            self.capmat = a(np.ascontiguousarray(S['CapMat'], dtype=np.float64))
            self.X = a(S['X'])
            self.xcol = a(np.asarray(S['xcol'], dtype=np.int64))
            hp = M.hand_part(S)                  # 0.24.69: a narcotic reads no hand need
            self.NH = a(hp[0]) if hp is not None else None
            self.NR = a(hp[1].astype(np.float64)) if hp is not None else None
        if M.item:
            it = np.asarray(S['ITEM'], dtype=np.int64)
            on = it < M.nitems
            if 'BOFF' in S:       # a row of a synthetic decision (synth.py) reads no b
                on = on & ~S['BOFF']
            self.item_idx = a(np.minimum(it, M.nitems - 1))
            self.item_on = a(on.astype(float))
            # b's gradient: each item's rows in row order, as indices into G (D x R+1). Rows with
            # no gradient are left out: a masked row's G is 0 (probability 0, never the pick), and
            # a synthetic decision's rows read no b (loss zeroes them, BOFF)
            keep = np.flatnonzero((on & np.asarray(S['MASK'], dtype=bool)).ravel())
            item = it.ravel()[keep]
            order = np.argsort(item, kind='stable')
            self.item_rows = a(((keep // R) * (R + 1) + keep % R)[order])
            self.item_starts = a(np.searchsorted(item[order], np.arange(M.nitems + 1)).astype(np.int64))
        self.Fm = a(Fm) if M.nf else None

    def _launch(self, name, n, args):
        self.k[name](((n + self.BLOCK - 1) // self.BLOCK,), (self.BLOCK,), args)

    def __call__(self, p):
        cp, M = self.cp, self.M
        q = M.unpack(p)
        Dn, R = self.Dn, self.R
        i64 = np.int64
        if M.theta:
            NT = cp.ascontiguousarray(self.N @ cp.asarray(M.theta_read(q['theta'])))   # D x J
            s = cp.empty((Dn, R))
            self._launch('cap_scores', Dn * R, (NT, self.capid, self.capmat, s, i64(Dn), i64(R), i64(self.J)))
            s += cp.einsum('drx,dx->dr', self.X, NT[:, self.xcol])
            if self.NH is not None:              # 0.24.69 (Model.hand_part)
                NTH = cp.ascontiguousarray(self.NH @ cp.asarray(M.theta_read(q['theta'])))
                sH = cp.empty((Dn, R))
                self._launch('cap_scores', Dn * R, (NTH, self.capid, self.capmat, sH, i64(Dn), i64(R), i64(self.J)))
                sH += cp.einsum('drx,dx->dr', self.X, NTH[:, self.xcol])
                s -= sH * self.NR
        else:
            s = cp.zeros((Dn, R))
        if M.item:
            s += cp.asarray(q['b'])[self.item_idx] * self.item_on
        if M.nf:
            s += self.Fm @ cp.asarray(q['w'])
        logit = s - q['kappa'] * self.inha
        logit = cp.where(self.mask, logit, -cp.inf)
        if M.outside:
            uo = cp.asarray(q['uout'])
            u0 = self.N @ uo[:-1] + uo[-1]
            if self.syn is not None:   # a synthetic decision is a pick by construction: no outside option
                u0 = cp.where(self.syn, -cp.inf, u0)
        else:
            u0 = cp.full(Dn, -cp.inf)
        full = cp.concatenate([logit, u0[:, None]], axis=1)
        m = full.max(axis=1, keepdims=True)
        e = cp.exp(full - m)
        Z = e.sum(axis=1, keepdims=True)
        G = e / Z                                                       # P, then dF/dlogit (D x R+1)
        logp = full[self.ar, self.y] - m[:, 0] - cp.log(Z[:, 0])
        f = -logp.sum() if self.W is None else -(self.W * logp).sum()
        G[self.ar, self.y] -= 1.0
        if self.W is not None:
            G *= self.W[:, None]
        Gr = G[:, :R]; Go = G[:, R]
        grad = np.zeros(M.P)
        if M.theta:
            E = cp.empty((Dn, self.J))
            self._launch('cap_grad', Dn * self.J, (G, i64(R + 1), self.capid, self.capmat, E, i64(Dn), i64(R), i64(self.J)))
            E[:, self.xcol] += cp.einsum('drx,dr->dx', self.X, Gr)
            gTd = self.N.T @ E
            if self.NH is not None:              # 0.24.69: a narcotic's rows, off the hand needs
                GN = cp.zeros_like(G)
                GN[:, :R] = Gr * self.NR
                EN = cp.empty((Dn, self.J))
                self._launch('cap_grad', Dn * self.J, (GN, i64(R + 1), self.capid, self.capmat, EN, i64(Dn), i64(R), i64(self.J)))
                EN[:, self.xcol] += cp.einsum('drx,dr->dx', self.X, GN[:, :R])
                gTd -= self.NH.T @ EN
            gT = cp.asnumpy(gTd)
            if M.fixed is not None:
                gT[M.fixed] = 0.0
            a, b = M.off['theta']; grad[a:b] = gT.ravel()
        if M.item:
            gb = cp.empty(M.nitems)
            self.k['segment_sum']((M.nitems,), (256,), (G, self.item_rows, self.item_starts, gb))
            a, b = M.off['b']; grad[a:b] = cp.asnumpy(gb)
        if M.kappa:
            grad[M.off['kappa'][0]] = -float((Gr * self.inha).sum())
        if M.outside:
            a, b = M.off['uout']
            grad[a:b - 1] = cp.asnumpy(self.N.T @ Go); grad[b - 1] = float(Go.sum())
        if M.nf:
            a, b = M.off['w']; grad[a:b] = cp.asnumpy(cp.einsum('drf,dr->f', self.Fm, Gr))
        return M._add_prior(p, float(f), grad), grad


def lbfgs(fun, x0, maxiter=300, m=12, tol=1e-6, verbose=False, bounds=None):
    """Minimise fun (x -> (f, grad)) from x0: (x, f, the last iteration). bounds: None, or (lb, ub)
    arrays over x (Model.box; -inf / inf = none, lb == ub = held) for the projected variant
    (lbfgs_box). With None this is the optimiser every fit used before the bounds, unchanged."""
    if bounds is not None:
        return lbfgs_box(fun, x0, bounds[0], bounds[1], maxiter=maxiter, m=m, tol=tol, verbose=verbose)
    x = x0.copy(); f, g = fun(x)
    S_, Y_ = [], []
    for it in range(maxiter):
        q = g.copy(); al = []
        for s, y in reversed(list(zip(S_, Y_))):
            a = s @ q / (y @ s); al.append(a); q -= a * y
        if S_:
            q *= (S_[-1] @ Y_[-1]) / (Y_[-1] @ Y_[-1])
        else:
            q *= 1.0 / max(1.0, np.linalg.norm(g))
        for (s, y), a in zip(zip(S_, Y_), reversed(al)):
            bb = y @ q / (y @ s); q += s * (a - bb)
        d = -q
        gd = g @ d
        if gd >= 0:
            d = -g; gd = -(g @ g); S_, Y_ = [], []
        t = 1.0
        while True:
            xn = x + t * d; fn, gn = fun(xn)
            if fn <= f + 1e-4 * t * gd or t < 1e-10:
                break
            t *= 0.5
        s = xn - x; y = gn - g
        if s @ y > 1e-10:
            S_.append(s); Y_.append(y)
            if len(S_) > m:
                S_.pop(0); Y_.pop(0)
        rel = abs(f - fn) / max(1.0, abs(f))
        x, f, g = xn, fn, gn
        if verbose and it % 20 == 0:
            print(it, f, np.linalg.norm(g))
        if rel < 1e-9 or np.linalg.norm(g, np.inf) < tol:
            break
    return x, f, it


def lbfgs_box(fun, x0, lb, ub, maxiter=300, m=12, tol=1e-6, verbose=False):
    """lbfgs within lb <= x <= ub: a projected L-BFGS (the active-set heuristic of L-BFGS-B
    without its Cauchy point). Each iteration: the active set is the coordinates on a bound whose
    gradient pushes out of the box (and every held one, lb == ub); the two-loop direction is
    computed on the gradient with them zeroed and keeps them still; the step x + t d is projected
    on the box, with the Armijo test on the projected step. Stops as lbfgs does (a relative change
    under 1e-9, or a gradient under tol: here the projected gradient), or when even a steepest
    descent step finds no decrease (a quasi-Newton step that finds none drops the memory and
    retries). x0 is projected first."""
    lb = np.asarray(lb, dtype=float); ub = np.asarray(ub, dtype=float)
    held = lb == ub
    x = np.clip(x0, lb, ub); f, g = fun(x)
    S_, Y_ = [], []
    it = 0
    for it in range(maxiter):
        act = held | ((x <= lb) & (g > 0)) | ((x >= ub) & (g < 0))
        gf = np.where(act, 0.0, g)
        q = gf.copy(); al = []
        for s, y in reversed(list(zip(S_, Y_))):
            a = s @ q / (y @ s); al.append(a); q -= a * y
        if S_:
            q *= (S_[-1] @ Y_[-1]) / (Y_[-1] @ Y_[-1])
        else:
            q *= 1.0 / max(1.0, np.linalg.norm(gf))
        for (s, y), a in zip(zip(S_, Y_), reversed(al)):
            bb = y @ q / (y @ s); q += s * (a - bb)
        d = np.where(act, 0.0, -q)
        if g @ d >= 0:
            d = -gf; S_, Y_ = [], []
        t = 1.0
        while True:
            xn = np.clip(x + t * d, lb, ub); fn, gn = fun(xn)
            dec = g @ (xn - x)
            if fn <= f + 1e-4 * min(dec, 0.0) or t < 1e-10:
                break
            t *= 0.5
        if not fn <= f:                     # no decrease at the smallest step: stay
            if not S_:
                break
            S_, Y_ = [], []
            continue
        s = xn - x; y = gn - g
        if s @ y > 1e-10:
            S_.append(s); Y_.append(y)
            if len(S_) > m:
                S_.pop(0); Y_.pop(0)
        rel = abs(f - fn) / max(1.0, abs(f))
        x, f, g = xn, fn, gn
        if verbose and it % 20 == 0:
            print(it, f, np.linalg.norm(g))
        pg = np.clip(x - g, lb, ub) - x       # the projected gradient (0 at a box-constrained optimum)
        if rel < 1e-9 or np.linalg.norm(pg, np.inf) < tol:
            break
    return x, f, it


def fit(model, S, maxiter=400, verbose=False):
    Fm, _ = row_features(S, model.feat_spec)
    fun = model.objective(S, Fm)
    p, f, it = lbfgs(fun, model.init(), maxiter=maxiter, verbose=verbose, bounds=model.box())
    return p


# ---------------------------------------------------------------------------
# metrics on a (held-out) set
# ---------------------------------------------------------------------------
def evaluate(model, S, p, item_rank_without_pos=True):
    """Per decision: logp (the model's own likelihood), and for picks: page hit@1 / page logp
    (within the shown page), full-set hit@1/hit@8 (rank of the chosen item among every
    candidate by item score: no kappa, no slot term), menu-set hit@8 / logp (within H\\A)."""
    Fm, _ = row_features(S, model.feat_spec)
    f, g, logp, P = model.loss(S, p, Fm, prior=False)
    s, logit, u0 = model.scores(S, p, Fm)
    if item_rank_without_pos and 'pos' in model.feat_spec:
        q = model.unpack(p)
        pos_idx = [i for i, n in enumerate(model.fnames) if n.startswith('slot')]
        s_rank = s - Fm[..., pos_idx] @ q['w'][pos_idx]
    else:
        s_rank = s
    return metrics_from_scores(S, s, s_rank, logp)


def metrics_from_scores(S, s_page, s_rank, logp=None, tiebreak=None):
    """s_page: score used within the page; s_rank: score used to build a new page."""
    res = []
    Dn, R = S['CAPID'].shape
    rng = np.random.default_rng(0)
    syn = S.get('SYN')
    for d in range(Dn):
        y = S['Y'][d]
        rec = {'launch': S['LA'][d], 'out': S['OUT'][d], 'logp': None if logp is None else float(logp[d])}
        if syn is not None and syn[d]:
            # a synthetic decision (synth.py) is trained on, never evaluated: no metric at all
            res.append({'launch': S['LA'][d], 'out': S['OUT'][d], 'logp': None, 'synthetic': True})
            continue
        if y >= 0:
            mask = S['MASK'][d]
            onA = mask & (S['INHA'][d] == 0)
            onH = mask & (S['INHA'][d] == 1)
            tb = tiebreak[d] if tiebreak is not None else rng.random(R) * 1e-9
            sr = np.where(mask, s_rank[d] + tb * 1e-6, -np.inf)
            rank = int((sr > sr[y]).sum())
            rec['full_rank'] = rank
            rec['full_hit1'] = rank == 0; rec['full_hit8'] = rank < 8
            if onA[y]:
                sp = np.where(onA, s_page[d] + tb * 1e-6, -np.inf)
                rec['page_hit1'] = bool((sp > sp[y]).sum() == 0)
                z = sp[onA]; z = z - z.max()
                rec['page_logp'] = float(sp[y] - sp[onA].max() - np.log(np.exp(z).sum()))
                rec['page_n'] = int(onA.sum())
            if onH[y]:
                sh = np.where(onH, s_rank[d] + tb * 1e-6, -np.inf)
                rh = int((sh > sh[y]).sum())
                rec['menu_hit8'] = rh < 8; rec['menu_hit1'] = rh == 0
                z = sh[onH]; m = z.max()
                rec['menu_logp'] = float(sh[y] - m - np.log(np.exp(z - m).sum()))
                rec['menu_n'] = int(onH.sum())
        res.append(rec)
    return res


def summarize(res, nboot=2000, seed=1):
    """Means with launch-bootstrap 95% CIs (boot_mean: launches without a value are not drawn)."""
    out = {}
    launches = sorted({r['launch'] for r in res})
    by = defaultdict(list)
    for r in res:
        by[r['launch']].append(r)
    keys = {
        'key_page_hit1': lambda r: r.get('page_hit1') if r['out'] in ('key', 'wheel') else None,
        'key_page_nll': lambda r: -r['page_logp'] if r['out'] in ('key', 'wheel') and 'page_logp' in r else None,
        'key_full_hit8': lambda r: r.get('full_hit8') if r['out'] in ('key', 'wheel') else None,
        'key_full_hit1': lambda r: r.get('full_hit1') if r['out'] in ('key', 'wheel') else None,
        'menu_full_hit8': lambda r: r.get('full_hit8') if r['out'] == 'menu' else None,
        'menu_set_hit8': lambda r: r.get('menu_hit8') if r['out'] == 'menu' else None,
        'menu_set_nll': lambda r: -r['menu_logp'] if r['out'] == 'menu' and 'menu_logp' in r else None,
        'pick_nll': lambda r: -r['logp'] if r['out'] != 'nothing' and r['logp'] is not None else None,
        'all_nll': lambda r: -r['logp'] if r['logp'] is not None else None,
    }
    for k, fn in keys.items():
        per = {l: [float(v) for v in (fn(r) for r in by[l]) if v is not None] for l in launches}
        b = boot_mean(per, nboot, seed)
        if b is not None:
            out[k] = b
    return out


def paired(resA, resB, key_fn, nboot=2000, seed=2):
    """Mean difference A - B per decision, launch bootstrap CI."""
    rng = np.random.default_rng(seed)
    by = defaultdict(list)
    for a, b in zip(resA, resB):
        va, vb = key_fn(a), key_fn(b)
        if va is None or vb is None:
            continue
        by[a['launch']].append(float(va) - float(vb))
    launches = sorted(by)
    tot = [v for l in launches for v in by[l]]
    bs = []
    for _ in range(nboot):
        pick = rng.choice(len(launches), len(launches))
        vals = [v for i in pick for v in by[launches[i]]]
        bs.append(np.mean(vals))
    return float(np.mean(tot)), float(np.percentile(bs, 2.5)), float(np.percentile(bs, 97.5)), len(tot)
