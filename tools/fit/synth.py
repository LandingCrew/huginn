"""Rule-labelled synthetic decisions for the buff / debuff / potion effects, built from real
logged moments (the data side of the buff-pairs design, 2026-12-06).

usage: python synth.py [<v3 file> ...] [--pkl v3.pkl] --dump Huginn_All.csv
                       [--scenarios buff-scenarios.csv] [--out synth.pkl] [--seed 1]
                       [--max-per-scenario 150] [--max-weight 1] [--min-contexts 3]
                       [--log-caps-since 0.24.30] [--char ID ...] [--only ID ...]
                       [--no-cross-real]

The scenarios are docs/architecture/9-data/buff-scenarios.csv: one row per statement of the
form "in a moment like this, with these potions in the bag, the player takes this one" (or
"keeps the real pick"). For each active scenario this script

  1. selects the real logged moments (contexts, with their decision) whose need vector meets
     the scenario's condition, from every character and file given (`--char` narrows it);
  2. draws at most --max-per-scenario of them (seeded: the same inputs and seed give the same
     file, byte for byte);
  3. inserts the scenario's potion / poison rows into the moment's real candidate set: forms
     from the item dump (`hg dump all`: Huginn_All.csv; single-effect potions only, see
     item_pools), cap(i) as the log last wrote it for that form when a build at or after
     --log-caps-since logged it (the game grades a carried potion's live entry within what the
     character carries, 0.24.30, so the dump's static grades differ: 92 of 92 forms on
     2026-12-06), else the dump's; and the runtime cross-features a carried stack would read
     (stack_count for 2 carried, and skill_matches_hand, below);
  4. labels it: `pick:<role>` (the inserted item is the pick; real consumables carrying the
     same target column are taken out of the set, since they are the same answer) or `real`
     (the real pick stays the pick, the inserted items are present and not chosen; a moment
     whose real pick carries one of the inserted columns is skipped, so no label contradicts
     what the player did);
  5. weighs each such decision min(budget / n, --max-weight), so the scenario weighs its budget
     in pseudo-picks however many moments matched, unless fewer than budget / max-weight did
     (then it weighs less, and the report says so: a synthetic moment never outweighs a real
     pick at the default --max-weight 1).

Every synthetic decision carries synthetic=<scenario id>, its weight w, and the source decision
it came from. synth.pkl is self-contained (its own name tables, contexts and caps), so it merges
into any v3.pkl (common.load, when HUGINN_FIT_SYNTH names it): needs, columns, cross-features
and caps are mapped by name.

How the fit reads them (fitlib, only when some are present): each decision's log-likelihood
times its weight; no outside option (a synthetic decision is a pick by construction: it states
a ranking, not whether to pick at all); no page or menu cost (kappa gets no gradient); no b on
any of its rows, read or learned (b is the character's own and learns from real decisions only;
the rules are about theta); never evaluated (cv folds, honest.py's online replay and A*'s
temperature see only the real decisions; a launch with only synthetic decisions is trained on by
every fold).

skill_matches_hand -- NOT IN THE GAME YET. A planned runtime cross-feature (a sibling of
ammo_matches_launcher in src/core/CrossFeatures.h): 1 when a fortify-skill / fortify-combat
potion's (or food's) skill matches what is in hand, max over both hands:

    loadout_destruction -> fortify_skill_destruction     loadout_archery     -> fortify_skill_archery
    loadout_conjuration -> fortify_skill_conjuration     loadout_one_handed  -> fortify_skill_one_handed
    loadout_restoration -> fortify_skill_restoration     loadout_two_handed  -> fortify_skill_two_handed
    loadout_alteration  -> fortify_skill_alteration      loadout_shield      -> fortify_skill_block
    loadout_illusion    -> fortify_skill_illusion        hands_empty         -> fortify_combat_unarmed

else 0 (loadout_staff and loadout_quarterstaff match nothing: a staff casts at its record's
numbers, and the quarterstaff is the mage's walking stick; open), and never for a narcotic
(NO_MATCH_COLS, game 0.24.66: LoreRim's Skoomas fortify one-handed, two-handed and unarmed for
3 minutes and damage maximum magicka and stamina by 100 for 30, and one ranked second at a
wolf fight's onset with a sword in hand). synth.py computes it for every
row of a synthetic context, and (unless --no-cross-real) merge() also writes it onto the real
rows of the log, so the fit can learn it from both. It is a new effect column of the fit
(`skill_matches_hand`) with no obvious pair and no effects.csv row; a bootstrap exported with
it carries a column the game does not read until CrossFeatures.h has it.

Not here: the shape of the prior (family x situation weights at 0, buff weights >= 0) is the
fit's, not the data's: a `real` scenario pushes the inserted item below the real pick, which a
free fit can do with a negative weight.
"""
import argparse
import csv
import math
import pickle
import random
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

from common import (CAP, DATA, EFFECTS_CSV, F, FLAGS, FORM, KIND, NEEDS_CSV, SYN_ROW, UID, X, work)

SCENARIOS_CSV = DATA / 'buff-scenarios.csv'
SYNTH_VERSION = 1
CROSS = 'skill_matches_hand'

# The hand needs and the fortify column each one matches (see the module docstring).
HAND_SKILL = {
    'loadout_destruction': 'fortify_skill_destruction',
    'loadout_conjuration': 'fortify_skill_conjuration',
    'loadout_restoration': 'fortify_skill_restoration',
    'loadout_alteration': 'fortify_skill_alteration',
    'loadout_illusion': 'fortify_skill_illusion',
    'loadout_archery': 'fortify_skill_archery',
    'loadout_one_handed': 'fortify_skill_one_handed',
    'loadout_two_handed': 'fortify_skill_two_handed',
    'loadout_shield': 'fortify_skill_block',
    'hands_empty': 'fortify_combat_unarmed',
}
HAND_ON = 0.5                     # a loadout need is a step (0 / 1); on at >= 0.5
# A cap carrying one of these never matches (game 0.24.66, core/CrossFeatures.h SkillMatchesHand).
NO_MATCH_COLS = ('narcotic',)
# The kinds whose rows skill_matches_hand is written on: what the player drinks or eats.
SKILL_MATCH_KINDS = ('Potion', 'Food')
# Needs the game evaluates to 0 today (src/core/NeedEvaluator.cpp: "deferred"): an active
# scenario may not depend on one.
DEFERRED_NEEDS = ('healing_blocked', 'target_magicka_low', 'target_stamina_low', 'sneak_detected')
# Condition macros: the max over a group of needs.
MACROS = {
    '@spell': ('loadout_destruction', 'loadout_conjuration', 'loadout_restoration', 'loadout_alteration',
               'loadout_illusion'),
    '@weapon': ('loadout_one_handed', 'loadout_two_handed', 'loadout_archery', 'loadout_quarterstaff'),
    '@hand_skill': tuple(HAND_SKILL),
}
KINDS = {'potion': 'Potion', 'poison': 'Poison'}
CONSUMABLE_KINDS = ('Potion', 'Poison', 'Food')
STATUSES = ('active', 'deferred', 'no_items', 'dropped')
OUTCOMES = ('any', 'pick', 'nothing')
# stack_count (core/CrossFeatures.h StackCount) of an inserted stack: 2 carried, the commonest
# potion stack in the logs (0.36).
STACK_DEFAULT = math.log1p(2) / math.log1p(20)
# Item pools: a dump form is a candidate for column c when c is its only specific effect column
# ("pure": no Welkynd Stone, Skooma or Plunder standing in for one effect), it is playable, its
# value is in (0, MAX_VALUE] (no quest phials, bard songs or placeholders) and its grade of c is
# at least MIN_GRADE (no permanent +10 relics).
MAX_VALUE = 1000
MIN_GRADE = 0.1

CLAUSE = re.compile(r'^(?P<term>@?\w+(?:\((?P<args>[@\w,\s]+)\))?)\s*(?P<op>>=|<=|>|<)\s*(?P<val>-?\d+(?:\.\d+)?)$')
INSERT = re.compile(r'^(?P<role>\w+)\s*=\s*(?P<kind>potion|poison)\s*:\s*(?P<spec>[\w|()]+)$')
OPS = {'>=': lambda a, b: a >= b, '<=': lambda a, b: a <= b, '>': lambda a, b: a > b, '<': lambda a, b: a < b}


# ---------------------------------------------------------------------------
# the scenario file
# ---------------------------------------------------------------------------
def csv_ids(path, key='id'):
    with open(path, encoding='utf-8') as f:
        return [r[key] for r in csv.DictReader(f)]


def effect_levels(path=EFFECTS_CSV):
    with open(path, encoding='utf-8') as f:
        return {r['id']: r['level'] for r in csv.DictReader(f)}


def parse_term(term):
    """'need', '@macro', 'max(a,b,...)' or 'min(...)' -> (fn, needs)."""
    m = re.match(r'^(max|min)\((.*)\)$', term)
    if m:
        names = []
        for a in m.group(2).split(','):
            a = a.strip()
            names += list(MACROS[a]) if a in MACROS else [a]
        return (max if m.group(1) == 'max' else min), tuple(names)
    if term in MACROS:
        return max, MACROS[term]
    return max, (term,)


def parse_condition(text):
    """'a>=0.5; max(b,c)<0.3' -> [(text, fn, needs, op, value)]. Empty = always."""
    out = []
    for c in (x.strip() for x in text.split(';')):
        if not c:
            continue
        m = CLAUSE.match(c.replace(' ', ''))
        if not m:
            raise ValueError(f'condition clause {c!r} does not read as <need|max(..)|min(..)|@macro> <op> <number>')
        fn, needs = parse_term(m.group('term'))
        out.append((c, fn, needs, m.group('op'), float(m.group('val'))))
    return out


def parse_spec(spec):
    """An insert spec: a column, 'matched', 'mismatched' or 'oneof(a|b|...)' -> (how, columns)."""
    if spec in ('matched', 'mismatched'):
        return spec, ()
    m = re.match(r'^oneof\(([\w|]+)\)$', spec)
    if m:
        return 'oneof', tuple(x for x in m.group(1).split('|') if x)
    return 'col', (spec,)


def parse_inserts(text):
    out = []
    for c in (x.strip() for x in text.split(';')):
        if not c:
            continue
        m = INSERT.match(c)
        if not m:
            raise ValueError(f'insert {c!r} does not read as <role>=<potion|poison>:<column|matched|mismatched|oneof(a|b)>')
        how, cols = parse_spec(m.group('spec'))
        out.append({'role': m.group('role'), 'kind': KINDS[m.group('kind')], 'how': how, 'cols': cols})
    return out


def condition_needs(cond):
    return sorted({n for _, _, needs, _, _ in cond for n in needs})


def read_scenarios(path=SCENARIOS_CSV, needs_csv=NEEDS_CSV, effects_csv=EFFECTS_CSV, pools=None):
    """The scenario file -> list of dicts (the row's fields, parsed). Raises ValueError, naming the
    row, on: an unknown status / outcome / need / column / role, a deferred need in an active
    scenario, a `real` label on an outcome other than pick, or (with pools: {(kind, column):
    [forms]}) an active scenario whose item has no candidate in the dump."""
    needs_ok = set(csv_ids(needs_csv))
    levels = effect_levels(effects_csv)
    hand_cols = set(HAND_SKILL.values())
    out, seen = [], set()
    with open(path, encoding='utf-8') as f:
        rows = list(csv.DictReader(f))
    for r in rows:
        sid = r['id'].strip()
        try:
            if not sid or sid in seen:
                raise ValueError('empty or repeated id')
            seen.add(sid)
            status = r['status'].strip()
            if status not in STATUSES:
                raise ValueError(f'status {status!r} is not one of {STATUSES}')
            cond = parse_condition(r['condition'])
            for n in condition_needs(cond):
                if n not in needs_ok:
                    raise ValueError(f'need {n!r} is not in needs.csv')
                if status == 'active' and n in DEFERRED_NEEDS:
                    raise ValueError(f'need {n!r} is deferred (the game reads 0): mark the scenario deferred')
            outcome = r['outcome'].strip() or 'any'
            if outcome not in OUTCOMES:
                raise ValueError(f'outcome {outcome!r} is not one of {OUTCOMES}')
            inserts = parse_inserts(r['insert'])
            roles = [i['role'] for i in inserts]
            if len(set(roles)) != len(roles):
                raise ValueError('a role is named twice')
            for i in inserts:
                for c in i['cols']:
                    if levels.get(c) != 'specific':
                        raise ValueError(f'column {c!r} is not a specific column of effects.csv')
                if i['how'] in ('matched', 'mismatched') and i['kind'] != 'Potion':
                    raise ValueError('matched / mismatched are potions')
            label = r['label'].strip()
            if label == 'real':
                if outcome != 'pick':
                    raise ValueError('label real needs outcome pick (a real pick to keep)')
            elif label.startswith('pick:'):
                if label[5:] not in roles:
                    raise ValueError(f'label {label!r} names no inserted role')
            else:
                raise ValueError(f'label {label!r} is not pick:<role> or real')
            skip = tuple(c.strip() for c in r['skip_real'].split(';') if c.strip())
            for c in skip:
                if c not in levels:
                    raise ValueError(f'skip_real column {c!r} is not in effects.csv')
            budget = float(r['budget'] or 0)
            if status == 'active' and not budget > 0:
                raise ValueError('an active scenario needs a budget > 0')
            if status == 'active' and pools is not None:
                for i in inserts:
                    cols = sorted(hand_cols) if i['how'] in ('matched', 'mismatched') else i['cols']
                    if not any(pools.get((i['kind'], c)) for c in cols):
                        raise ValueError(f'no {i["kind"]} in the dump carries {"/".join(cols)}: mark it no_items')
        except (ValueError, KeyError) as e:
            raise ValueError(f'{path}: scenario {sid or "?"}: {e}') from None
        out.append({'id': sid, 'group': r['group'].strip(), 'status': status, 'condition': cond,
                    'condition_text': r['condition'].strip(), 'outcome': outcome, 'inserts': inserts,
                    'label': label, 'skip_real': skip, 'budget': budget, 'rationale': r.get('rationale', '')})
    return out


# ---------------------------------------------------------------------------
# the item dump
# ---------------------------------------------------------------------------
def read_dump(path, levels=None):
    """Huginn_All.csv (hg dump all) streamed -> {(kind, formID): {'name', 'plugin', 'playable',
    'value', 'cap': {column: grade}, 'specific': frozenset}} for potions and poisons. The cap is
    the form's (written on its first effect line); `specific` its specific effect columns."""
    levels = levels or effect_levels()
    out = {}
    with open(path, encoding='utf-8', errors='replace', newline='') as f:
        for row in csv.DictReader(f):
            kind = row['kind']
            if kind not in ('Potion', 'Poison'):
                continue
            k = (kind, row['formID'].upper())
            it = out.get(k)
            if it is None:
                try:
                    value = float(row['value'] or 0)
                except ValueError:
                    value = 0.0
                it = out[k] = {'name': row['name'], 'plugin': row['plugin'], 'playable': row['playable'] == '1',
                               'value': value, 'cap': {}}
            if row['cap'] and not it['cap']:
                it['cap'] = {c: float(v) for c, v in (x.split('=', 1) for x in row['cap'].split(';') if '=' in x)}
    for it in out.values():
        it['specific'] = frozenset(c for c, v in it['cap'].items() if levels.get(c) == 'specific' and v > 0)
    return out


def item_pools(items):
    """{(kind, column): [formID, ...] sorted}: the pure candidates of each column (MAX_VALUE,
    MIN_GRADE above)."""
    pools = defaultdict(list)
    for (kind, fid), it in items.items():
        if not it['playable'] or not 0 < it['value'] <= MAX_VALUE or len(it['specific']) != 1 or not it['name']:
            continue
        (c,) = it['specific']
        if it['cap'].get(c, 0) >= MIN_GRADE:
            pools[(kind, c)].append(fid)
    return {k: sorted(v) for k, v in pools.items()}


# ---------------------------------------------------------------------------
# skill_matches_hand
# ---------------------------------------------------------------------------
def matched_columns(need):
    """The fortify columns the hands match ({need name: value})."""
    return {c for n, c in HAND_SKILL.items() if need.get(n, 0.0) >= HAND_ON}


def skill_matches_hand(cap, need):
    """1.0 when the cap ({column: grade}) carries a fortify column the hands match, else 0.0;
    0.0 for a narcotic (NO_MATCH_COLS)."""
    if any(cap.get(c, 0.0) > 0 for c in NO_MATCH_COLS):
        return 0.0
    return 1.0 if any(cap.get(c, 0.0) > 0 for c in matched_columns(need)) else 0.0


# ---------------------------------------------------------------------------
# the source data
# ---------------------------------------------------------------------------
class Names:
    """A growing name table (cols, needs, cross) with its index."""

    def __init__(self, names):
        self.names = list(names)
        self.ix = {n: i for i, n in enumerate(self.names)}

    def get(self, name):
        if name not in self.ix:
            self.ix[name] = len(self.names)
            self.names.append(name)
        return self.ix[name]


def prepare(D):
    """Each decision's context, rows and chosen row (as common.load sets them)."""
    for d in D['decs']:
        if 'C' in d:
            continue
        c = D['ctxs'].get(d['ctxkey']) if d['ctxkey'] else None
        d['C'] = c
        d['rows'] = (c['rows'] if c else []) + d['add']
        d['chosen'] = d['rows'][d['row']] if 0 <= d['row'] < len(d['rows']) else None
    return D


def moments(D, chars=None):
    """The usable decisions grouped by context, in log order: [(ctxkey, [decision, ...])].
    The decisions build() would drop (no context, the simonrim list, a transient spell) are left
    out, and so are synthetic decisions already merged."""
    from fitlib import SIMONRIM, TRANSIENT
    by = defaultdict(list)
    for d in sorted(D['decs'], key=lambda d: (d['launch'], d['seq'])):
        if (d.get('synthetic') or d['C'] is None or d['list'] == SIMONRIM or d['name'] in TRANSIENT
                or (chars and d['char'] not in chars)):
            continue
        by[d['ctxkey']].append(d)
    return list(by.items())


def decision_for(decs, outcome):
    """The context's decision a scenario reads: the first pick (outcome pick), the first nothing
    record (nothing), or the first decision (any); None when there is none."""
    for d in decs:
        if outcome == 'any' or (outcome == 'pick' and d['out'] != 'nothing' and d['chosen'] is not None) or \
                (outcome == 'nothing' and d['out'] == 'nothing'):
            return d
    return None


def holds(cond, need):
    return all(OPS[op](fn(need.get(n, 0.0) for n in needs), v) for _, fn, needs, op, v in cond)


def candidate_columns(ins, matched, pools):
    """The columns an insert may take in a context with these matched hand columns."""
    if ins['how'] == 'matched':
        cols = sorted(matched)
    elif ins['how'] == 'mismatched':
        cols = sorted(set(HAND_SKILL.values()) - matched)
    else:
        cols = list(ins['cols'])
    return [c for c in cols if pools.get((ins['kind'], c))]


# ---------------------------------------------------------------------------
# generation
# ---------------------------------------------------------------------------
def latest_logged_caps(D, since=None):
    """{(kind, formID): cap id}: the cap the log last wrote for each potion / poison form (by the
    context's utc), from builds at or after `since` only ('0.24.30'; None = any). Dynamic (FF)
    forms are left out: the dump does not hold them."""
    from fitlib import version
    lo = version(since) if since else None
    out = {}
    for ctx in sorted(D['ctxs'].values(), key=lambda c: c.get('utc') or ''):
        if lo is not None:
            seg = ctx.get('seg')
            b = D['heads'][seg]['build'] if seg is not None and 0 <= seg < len(D.get('heads', [])) else None
            if version(b) is None or version(b) < lo:
                continue
        for r in ctx['rows']:
            if (r[UID] == 0 and r[CAP] is not None and r[CAP] >= 0 and r[KIND] in ('Potion', 'Poison')
                    and not str(r[FORM]).upper().startswith('FF')):
                out[(r[KIND], str(r[FORM]).upper())] = r[CAP]
    return out


def generate(D, scenarios, items, seed=1, max_per=150, min_contexts=3, chars=None, only=None, max_weight=1.0,
             log_caps_since='0.24.30'):
    """The synthetic decisions of every active scenario (see the module docstring) -> the synth
    document (a dict; write() pickles it) and the report lines."""
    prepare(D)
    pools = item_pools(items)
    cols, needs, cross = Names(D['cols']), Names(D['needs']), Names(D['cross'])
    caps = list(D['caps'])
    capix = {c: i for i, c in enumerate(caps)}
    smh_col, smh_x = cols.get(CROSS), cross.get(CROSS)
    stack_x = cross.get('stack_count')
    capname = {}                                        # cap id -> {column name: grade}

    def cap_by_name(cid):
        if cid not in capname:
            capname[cid] = {} if cid < 0 else {cols.names[j]: v for j, v in caps[cid]}
        return capname[cid]

    def cap_id(byname):
        c = tuple(sorted((cols.get(n), v) for n, v in byname.items()))
        if c not in capix:
            capix[c] = len(caps)
            caps.append(c)
        return capix[c]

    # an inserted form's cap: the log's latest (a live entry, graded as the game grades what is
    # carried) when its effect columns are the dump's, else the dump's static one
    logged = latest_logged_caps(D, log_caps_since)
    levels = effect_levels()
    cap_check = Counter()
    item_cap = {}
    for k, it in items.items():
        cid = logged.get(k)
        if cid is None:
            item_cap[k] = (it['cap'], 'dump')
            continue
        a = cap_by_name(cid)
        same = set(a) == set(it['cap']) and all(abs(a[c] - it['cap'][c]) <= 1e-3 * max(1.0, abs(it['cap'][c])) for c in a)
        spec_same = frozenset(c for c, v in a.items() if v > 0 and levels.get(c) == 'specific') == it['specific']
        cap_check['same as the dump' if same else ('graded otherwise' if spec_same else 'columns differ')] += 1
        item_cap[k] = (a, 'log') if spec_same else (it['cap'], 'dump')

    def need_by_name(ctx):
        return {needs.names[k]: v for k, v in ctx['need'].items()}

    def with_smh(r, need):
        """r with its skill_matches_hand cross-feature recomputed for this need vector."""
        x = tuple((i, v) for i, v in r[X] if i != smh_x)
        if r[KIND] in SKILL_MATCH_KINDS and skill_matches_hand(cap_by_name(r[CAP]), need):
            x += ((smh_x, 1.0),)
        return r[:X] + (x,) + r[X + 1:] if x != r[X] else r

    groups = moments(D, chars)
    ctx_need = {}
    syn_ctxs, syn_decs, report = {}, [], []
    used_forms = Counter()
    cap_src = Counter()
    for sc in scenarios:
        if sc['status'] != 'active' or (only and sc['id'] not in only):
            report.append({'id': sc['id'], 'group': sc['group'], 'status': sc['status'], 'matched': 0, 'used': 0,
                           'w': 0.0, 'total': 0.0, 'why': 'not active' if sc['status'] != 'active' else 'not in --only'})
            continue
        rng = random.Random(f'huginn-synth {SYNTH_VERSION} {seed} {sc["id"]}')
        real_label = sc['label'] == 'real'
        cands = []
        for key, decs in groups:
            d = decision_for(decs, sc['outcome'])
            if d is None:
                continue
            if key not in ctx_need:
                ctx_need[key] = need_by_name(d['C'])
            need = ctx_need[key]
            if not holds(sc['condition'], need):
                continue
            matched = matched_columns(need)
            ok = True
            union = set()
            for ins in sc['inserts']:
                cc = candidate_columns(ins, matched, pools)
                if not cc:
                    ok = False
                    break
                union |= set(cc)
            if not ok:
                continue
            pick = d['chosen'] if d['out'] != 'nothing' else None
            if pick is not None:
                pc = cap_by_name(pick[CAP])
                if any(pc.get(c, 0) > 0 for c in sc['skip_real']):
                    continue
                if real_label and any(pc.get(c, 0) > 0 for c in union):
                    continue            # the real pick is itself one of the inserted answers
            cands.append((key, d))
        n_match = len(cands)
        if n_match < min_contexts:
            report.append({'id': sc['id'], 'group': sc['group'], 'status': sc['status'], 'matched': n_match, 'used': 0,
                           'w': 0.0, 'total': 0.0, 'why': f'fewer than {min_contexts} moments'})
            continue
        chosen = sorted(rng.sample(range(n_match), min(max_per, n_match)))
        w = sc['budget'] / len(chosen)
        capped = max_weight is not None and w > max_weight
        if capped:
            w = max_weight
        cols_used = Counter()
        chars_used = Counter()
        for ci in chosen:
            key, d = cands[ci]
            need = ctx_need[key]
            matched = matched_columns(need)
            taken, ins_rows, target_cols = set(), {}, {}
            # a form the moment already holds (or an earlier role took) is not inserted again:
            # build() keeps one row per form, so the copy would vanish
            present = {str(r[FORM]).upper() for r in d['rows']}
            for ins in sc['inserts']:
                cc = [c for c in candidate_columns(ins, matched, pools) if c not in taken] or \
                    candidate_columns(ins, matched, pools)
                col = cc[0] if len(cc) == 1 else rng.choice(cc)
                taken.add(col)
                pool = [f for f in pools[(ins['kind'], col)] if f not in present] or pools[(ins['kind'], col)]
                fid = pool[0] if len(pool) == 1 else rng.choice(pool)
                present.add(fid)
                it = items[(ins['kind'], fid)]
                icap, how = item_cap[(ins['kind'], fid)]
                cap_src[how] += 1
                x = ((stack_x, STACK_DEFAULT),)
                if ins['kind'] in SKILL_MATCH_KINDS and skill_matches_hand(icap, need):
                    x += ((smh_x, 1.0),)
                row = (fid, 0, ins['kind'], ins['kind'], cap_id(icap), F['eligible'] | SYN_ROW, -1, None, x,
                       None, None, None, None, None, None)
                ins_rows[ins['role']] = (row, it['name'])
                target_cols[ins['role']] = col
                cols_used[col] += 1
                used_forms[(ins['kind'], fid)] += 1
            rows = list(d['rows'])
            if real_label:
                chosen_ix = next(i for i, r in enumerate(rows) if r is d['chosen'])
                rows = [with_smh(r, need) for r in rows]
                out, form, name = d['out'], d['chosen'][FORM], d['name']
            else:
                role = sc['label'][5:]
                tcol = target_cols[role]
                # the same answer already in the bag is the same answer: out of the set
                rows = [with_smh(r, need) for r in rows
                        if not (r[KIND] in CONSUMABLE_KINDS and cap_by_name(r[CAP]).get(tcol, 0) > 0)]
                out, form, name = 'key', ins_rows[role][0][FORM], ins_rows[role][1]
                chosen_ix = None
            base = len(rows)
            order = [ins['role'] for ins in sc['inserts']]
            rows += [ins_rows[r][0] for r in order]
            if not real_label:
                chosen_ix = base + order.index(sc['label'][5:])
            skey = f'{sc["id"]}:{d["launch"]}:{d["seq"]}'
            ctx = {k: v for k, v in d['C'].items() if k != 'rows'}
            ctx.update(rows=rows, id=skey, src=d['ctxkey'])
            syn_ctxs[skey] = ctx
            syn_decs.append({
                'v': 3, 'seq': d['seq'] + 0.5, 'utc': d['C'].get('utc') or d['utc'], 'launch': d['launch'],
                'list': d['list'], 'char': d['char'], 'gen': d.get('gen', 1), 'out': out, 'form': form, 'name': name,
                'row': chosen_ix, 'src': 'Synth', 'via': '', 'case': '', 'how': '', 'kind': 'consume', 'confirmMs': 0,
                'repeat': 0, 'learned': 1, 'skip': '', 'ctxAgeMs': 0, 'open': [], 'preEquipped': 0, 'ep': None,
                'rid': None, 'seg': None, 'build': d['build'], 'add': [], 'skey': skey,
                'synthetic': sc['id'], 'w': w, 'synth_src': (d['launch'], d['seq'], d['out']),
                'synth_items': {r: (ins_rows[r][0][FORM], ins_rows[r][1], target_cols[r]) for r in order}})
            chars_used[d['char']] += 1
        report.append({'id': sc['id'], 'group': sc['group'], 'status': sc['status'], 'matched': n_match,
                       'used': len(chosen), 'w': w, 'total': w * len(chosen),
                       'why': f'budget {sc["budget"]:g} not reached (weight capped at {max_weight:g})' if capped else '',
                       'columns': dict(sorted(cols_used.items())), 'chars': dict(chars_used)})
    doc = {'kind': 'huginn-synth', 'version': SYNTH_VERSION, 'cols': cols.names, 'needs': needs.names,
           'cross': cross.names, 'caps': caps, 'ctxs': syn_ctxs, 'decs': syn_decs,
           'report': report, 'cap_check': dict(cap_check), 'cap_source': dict(cap_src),
           'items': {f'{k[0]}:{k[1]}': (items[k]['name'], n) for k, n in sorted(used_forms.items())}}
    return doc


def report_lines(doc, args=None):
    rep = doc['report']
    lines = [f'synth.py: {len(doc["decs"])} synthetic decisions from {len(doc["ctxs"])} moments, '
             f'{sum(r["used"] > 0 for r in rep)} of {len(rep)} scenarios used'
             + (f' (seed {args.seed}, at most {args.max_per_scenario} moments each)' if args else ''),
             f'potion / poison forms the log wrote a recent cap for, against the dump: {doc["cap_check"]}',
             f'inserted rows by cap source: {doc["cap_source"]}', '',
             f'{"scenario":28} {"group":10} {"status":9} {"match":>6} {"used":>5} {"chars":>5} {"w each":>7} {"total":>6}  '
             f'columns / why']
    by_group = defaultdict(lambda: [0, 0, 0.0])
    for r in rep:
        cols = ', '.join(f'{c} {n}' for c, n in (r.get('columns') or {}).items())
        lines.append(f'{r["id"]:28} {r["group"]:10} {r["status"]:9} {r["matched"]:6} {r["used"]:5} '
                     f'{len(r.get("chars") or {}):5} {r["w"]:7.3f} {r["total"]:6.1f}  '
                     + '; '.join(x for x in (r['why'], cols) if x))
        g = by_group[r['group']]
        g[0] += 1
        g[1] += r['used'] > 0
        g[2] += r['total']
    lines += ['', 'by group: scenarios (used) pseudo-picks']
    for g, (n, u, t) in sorted(by_group.items()):
        lines.append(f'  {g:12} {n:3} ({u:3}) {t:7.1f}')
    lines += ['', f'items inserted ({len(doc["items"])} forms):']
    for k, (name, n) in doc['items'].items():
        lines.append(f'  {k:18} {name[:44]:44} {n:5}')
    return lines


def write(doc, path):
    with open(path, 'wb') as f:
        pickle.dump(doc, f, protocol=5)


# ---------------------------------------------------------------------------
# merge (common.load, HUGINN_FIT_SYNTH)
# ---------------------------------------------------------------------------
def segments_without(D, name=CROSS):
    """The segments (v3load heads, by index) whose head does not carry cross-feature `name`, or
    None when D's heads do not say (a D built without v3load's head list): then the union rule,
    name in D['cross'], decides for every row. A log written before the game computed the
    feature (skill_matches_hand: 0.24.65) carries none of it, though a newer log in the same
    load names it in D['cross'] (the union of every head's names)."""
    heads = D.get('heads')
    if not heads or any('cross' not in h for h in heads):
        return None
    return {i for i, h in enumerate(heads) if name not in h['cross']}


def annotate_real(D, cross_ix, need_names=None, segs=None):
    """Write skill_matches_hand (cross-feature index cross_ix) onto the real rows of D: every row
    of a kind in SKILL_MATCH_KINDS whose cap carries a fortify column the context's hands match
    (decisions' added rows read their context's needs). segs: only the contexts and decisions of
    these segments (segments_without), or None for every one. Returns the rows set."""
    cols, caps = D['cols'], D['caps']
    need_names = need_names or D['needs']
    cache = {}

    def cap(cid):
        if cid not in cache:
            cache[cid] = {} if cid is None or cid < 0 else {cols[j]: v for j, v in caps[cid]}
        return cache[cid]

    def fix(rows, need):
        n = 0
        out = []
        for r in rows:
            if r[KIND] in SKILL_MATCH_KINDS and skill_matches_hand(cap(r[CAP]), need):
                r = r[:X] + (tuple(xv for xv in r[X] if xv[0] != cross_ix) + ((cross_ix, 1.0),),) + r[X + 1:]
                n += 1
            out.append(r)
        return out, n

    total = 0
    needs_of = {}
    for key, ctx in D['ctxs'].items():
        if segs is not None and ctx.get('seg') not in segs:
            continue
        need = {need_names[k]: v for k, v in ctx['need'].items()}
        needs_of[key] = need
        ctx['rows'], n = fix(ctx['rows'], need)
        total += n
    for d in D['decs']:
        if segs is not None and d.get('seg') not in segs:
            continue
        if d.get('add') and d.get('ctxkey') in needs_of:
            d['add'], n = fix(d['add'], needs_of[d['ctxkey']])
            total += n
    return total


def merge(D, syn, cross_real=True):
    """Merge a synth document into D (v3load's dict, before common.load sets each decision's
    context and rows): names mapped, caps de-duplicated, contexts keyed (launch, 'syn:<key>'),
    decisions appended. With cross_real, skill_matches_hand is also written onto D's real rows
    whose log head does not carry that cross-feature (segments_without: per head, so an older
    log is annotated beside a newer one that carries it). Returns a summary line."""
    if syn.get('kind') != 'huginn-synth' or syn.get('version') != SYNTH_VERSION:
        raise ValueError(f'not a synth.py document of version {SYNTH_VERSION}')
    if any(d.get('synthetic') for d in D['decs']):
        raise ValueError('D already holds synthetic decisions')
    lacking = segments_without(D)
    had_cross = (CROSS in D['cross']) if lacking is None else not lacking
    cols, needs, cross = Names(D['cols']), Names(D['needs']), Names(D['cross'])
    colmap = [cols.get(n) for n in syn['cols']]
    needmap = [needs.get(n) for n in syn['needs']]
    crossmap = [cross.get(n) for n in syn['cross']]
    D['cols'], D['needs'], D['cross'] = cols.names, needs.names, cross.names
    capix = {c: i for i, c in enumerate(D['caps'])}
    capmap = {}

    def mapcap(cid):
        if cid is None or cid < 0:
            return cid
        if cid not in capmap:
            c = tuple(sorted((colmap[j], v) for j, v in syn['caps'][cid]))
            if c not in capix:
                capix[c] = len(D['caps'])
                D['caps'].append(c)
            capmap[cid] = capix[c]
        return capmap[cid]

    n_real = annotate_real(D, cross.get(CROSS), segs=lacking) if (cross_real and not had_cross) else 0
    for skey, c in syn['ctxs'].items():
        ctx = dict(c)
        ctx['need'] = {needmap[k]: v for k, v in c['need'].items()}
        ctx['in'] = {needmap[k]: v for k, v in (c.get('in') or {}).items()}
        ctx['rows'] = [r[:CAP] + (mapcap(r[CAP]),) + r[CAP + 1:X] + (tuple((crossmap[i], v) for i, v in r[X]),) + r[X + 1:]
                       for r in c['rows']]
        D['ctxs'][(c['src'][0], f'syn:{skey}')] = ctx
    for d in syn['decs']:
        nd = dict(d)
        nd['ctxkey'] = (d['launch'], f'syn:{d["skey"]}')
        nd['add'] = []
        D['decs'].append(nd)
    D['synth'] = {'decs': len(syn['decs']), 'real_rows_annotated': n_real}
    w = sum(d['w'] for d in syn['decs'])
    return (f'synth: merged {len(syn["decs"])} synthetic decisions (total weight {w:.1f}, '
            f'{len({d["synthetic"] for d in syn["decs"]})} scenarios); {CROSS} written on {n_real} real rows'
            + (' (the log carries it already)' if had_cross
               else f' (in {len(lacking)} of {len(D["heads"])} log segments)' if lacking is not None else ''))


def merge_file(D, path, cross_real=True):
    with open(path, 'rb') as f:
        syn = pickle.load(f)
    return merge(D, syn, cross_real=cross_real and syn.get('cross_real', True))


# ---------------------------------------------------------------------------
def main(argv=None):
    ap = argparse.ArgumentParser(description='Rule-labelled synthetic decisions (buff / debuff / potion scenarios) '
                                             'from real logged moments -> synth.pkl in the work directory. '
                                             'Merge it into a fit with HUGINN_FIT_SYNTH=<synth.pkl>.')
    ap.add_argument('paths', nargs='*', help='v3 log file(s), oldest first (as v3load.py); or --pkl')
    ap.add_argument('--pkl', help='a v3.pkl written by v3load.py instead of log files')
    ap.add_argument('--dump', help='Huginn_All.csv (hg dump all); default: beside the first log file')
    ap.add_argument('--scenarios', default=str(SCENARIOS_CSV), help='the scenario file (default: %(default)s)')
    ap.add_argument('--out', help='the output pickle (default: synth.pkl in the work directory)')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--max-per-scenario', type=int, default=150, help='moments drawn per scenario at most')
    ap.add_argument('--min-contexts', type=int, default=3, help='a scenario with fewer matching moments is skipped')
    ap.add_argument('--max-weight', type=float, default=1.0,
                    help='the most one synthetic decision weighs (default 1: never more than a real pick; 0 = no cap)')
    ap.add_argument('--log-caps-since', default='0.24.30',
                    help='take an inserted form\'s cap from the log when a build at or after this logged it '
                         '(default %(default)s: live entries); "none" = always the dump\'s')
    ap.add_argument('--char', nargs='+', help='use only these characters\' moments (default: every character)')
    ap.add_argument('--only', nargs='+', help='generate only these scenario ids')
    ap.add_argument('--no-cross-real', action='store_true',
                    help=f'do not write {CROSS} onto the real rows when merging (synthetic rows always carry it)')
    a = ap.parse_args(argv)
    if bool(a.paths) == bool(a.pkl):
        ap.error('give the v3 log file(s) or --pkl, not both')
    dump = a.dump or (str(Path(a.paths[0]).with_name('Huginn_All.csv')) if a.paths else None)
    if not dump or not Path(dump).exists():
        ap.error(f'the item dump {dump!r} is not there: give --dump <Huginn_All.csv>')
    levels = effect_levels()
    items = read_dump(dump, levels)
    pools = item_pools(items)
    scenarios = read_scenarios(a.scenarios, pools=pools)
    if a.pkl:
        with open(a.pkl, 'rb') as f:
            D = pickle.load(f)
    else:
        import v3load
        D = v3load.load(a.paths)
    doc = generate(D, scenarios, items, seed=a.seed, max_per=a.max_per_scenario, min_contexts=a.min_contexts,
                   chars=set(a.char) if a.char else None, only=set(a.only) if a.only else None,
                   max_weight=a.max_weight or None,
                   log_caps_since=None if a.log_caps_since == 'none' else a.log_caps_since)
    doc['cross_real'] = not a.no_cross_real
    doc['args'] = {k: v for k, v in vars(a).items()}
    doc['source'] = {'paths': [str(Path(p).resolve()) for p in a.paths] or [str(Path(a.pkl).resolve())],
                     'dump': str(Path(dump).resolve()), 'scenarios': str(Path(a.scenarios).resolve())}
    out = Path(a.out) if a.out else work('synth.pkl')
    write(doc, out)
    lines = report_lines(doc, a)
    rep_path = out.with_name(out.stem + '_report.txt')
    rep_path.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print('\n'.join(lines))
    print(f'wrote {out} and {rep_path}')
    return doc


if __name__ == '__main__':
    main()
