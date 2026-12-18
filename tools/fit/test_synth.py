"""Tests for synth.py (rule-labelled synthetic decisions) and its merge into the fit: the
scenario file (the shipped one and the parser's refusals), skill_matches_hand on one and two
hands, the item pools, the weight budget, determinism, the labels (a mismatched potion is never
the pick; a `real` label keeps the real pick), the merge by name, and fitlib's reading of the
merged decisions (weights, no b and no outside option for them, never evaluated).

Run:  python tools/fit/test_synth.py     (exit 0 = pass; needs numpy)
"""
import copy
import csv
import io
import os
import pickle
import re
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(HERE))      # the fit scripts import their siblings by name

import common   # noqa: E402
import fitlib   # noqa: E402
import synth    # noqa: E402
from common import CAP, F, FLAGS, FORM, KIND, SYN_ROW, X   # noqa: E402

REPO = HERE.parents[1]

# ---------------------------------------------------------------------------
# a tiny world: a dump, a log (v3load's dict) and a scenario file
# ---------------------------------------------------------------------------
DUMP_HEAD = ['kind', 'formID', 'plugin', 'name', 'playable', 'value', 'effectColumn', 'effectKept', 'cap']
DUMP = [
    ('Potion', '000398F3', 'Potion of Fortify Destruction (Good)', 200,
     'fortify_skill=1;fortify_skill_destruction=1;delivery_self=1;consumable=1;kind_potion=1'),
    ('Potion', '000398EE', 'Potion of Fortify Destruction (Faint)', 120,
     'fortify_skill=0.55;fortify_skill_destruction=0.55;delivery_self=1;consumable=1;kind_potion=1'),
    ('Potion', '00039956', 'Potion of Fortify One-Handed (Good)', 200,
     'fortify_skill=0.76;fortify_skill_one_handed=0.76;delivery_self=1;consumable=1;kind_potion=1'),
    ('Potion', '0003994E', 'Potion of Fortify Marksman (Good)', 200,
     'fortify_skill=0.88;fortify_skill_archery=0.88;delivery_self=1;consumable=1;kind_potion=1'),
    ('Potion', '000398AC', 'Potion of Fortify Block (Good)', 150,
     'fortify_skill=1;fortify_skill_block=1;delivery_self=1;consumable=1;kind_potion=1'),
    ('Potion', '0B20E802', 'Welkynd Stone', 450,          # multi-effect: never in a pool
     'fortify_skill=1;fortify_skill_destruction=1;fortify_skill_restoration=1;kind_potion=1'),
    ('Potion', '0010201D', 'The White Phial (Full)', 10000,  # a quest item: never in a pool
     'fortify_skill=0.5;fortify_skill_archery=0.5;kind_potion=1'),
    ('Potion', '0003EAF4', 'Potion of Fortify Health (Faint)', 80,
     'fortify_vital=0.74;fortify_vital_health=0.74;kind_potion=1'),
    ('Poison', '00073F33', 'Poison of Damage Health (Good)', 80,
     'damage_health=0.52;damage_health_poison=0.52;kind_poison=1'),
]

NEEDS = ['in_combat', 'combat_onset', 'boss_fight', 'health_deficit', 'loadout_destruction', 'loadout_one_handed',
         'loadout_archery', 'loadout_shield', 'hands_empty', 'loadout_staff']
COLS = ['fortify_skill', 'fortify_skill_destruction', 'fortify_skill_one_handed', 'fortify_skill_archery',
        'school_destruction', 'restore', 'restore_health', 'kind_spell', 'kind_potion', 'stack_count']
CROSS = ['stack_count', 'covered']
HYBRID = {'in_combat': 1, 'combat_onset': 0.9, 'health_deficit': 0.1, 'loadout_destruction': 1, 'loadout_one_handed': 1}
MID = {'in_combat': 1, 'combat_onset': 0.01, 'health_deficit': 0.1, 'loadout_destruction': 1}

SCENARIO_HEAD = ['id', 'group', 'status', 'condition', 'outcome', 'insert', 'label', 'skip_real', 'budget', 'rationale']
SCENARIOS = [
    ['T_onset', 'onset', 'active', 'in_combat>=0.5; combat_onset>=0.5; loadout_destruction>=0.5', 'any',
     't=potion:fortify_skill_destruction; d1=potion:mismatched; d2=potion:mismatched', 'pick:t', 'restore_health', '6', ''],
    ['T_mid', 'midfight', 'active', 'in_combat>=0.5; combat_onset<0.1; @hand_skill>=0.5', 'pick',
     't=potion:matched', 'real', '', '4', ''],
    ['T_mismatch', 'mismatch', 'active', 'in_combat>=0.5; combat_onset>=0.5', 'pick',
     't=potion:mismatched; t2=potion:mismatched', 'real', '', '30', 'more than its moments: capped'],
    ['T_deferred', 'situation', 'deferred', 'sneak_detected>=0.5', 'any', 't=potion:fortify_skill_block', 'pick:t', '',
     '0', ''],
]


def write_csv(path, head, rows):
    with open(path, 'w', encoding='utf-8', newline='') as f:
        w = csv.writer(f)
        w.writerow(head)
        w.writerows(rows)
    return path


def write_dump(path):
    rows = []
    for kind, fid, name, value, cap in DUMP:
        cols = [c.split('=')[0] for c in cap.split(';')]
        spec = [c for c in cols if c.startswith(('fortify_skill_', 'fortify_vital_', 'damage_health_'))]
        for i, c in enumerate(spec):
            rows.append([kind, fid, 'Skyrim.esm', name, '1', str(value), c, '1', cap if i == 0 else ''])
    return write_csv(path, DUMP_HEAD, rows)


def fake_log():
    """v3load's dict: 8 hybrid fight starts (sword + destruction; 4 with a spell picked, 4 with
    nothing; each carries a real Fortify Destruction potion and a heal), 6 mid-fight moments
    with a spell picked, one with a heal picked (skip_real in T_onset reads it)."""
    CI = {c: j for j, c in enumerate(COLS)}
    NI = {n: k for k, n in enumerate(NEEDS)}
    caps = [((CI['school_destruction'], 1.0), (CI['kind_spell'], 1.0)),                    # 0 Firebolt
            ((CI['fortify_skill'], 1.0), (CI['fortify_skill_destruction'], 1.0), (CI['kind_potion'], 1.0)),  # 1 FD
            ((CI['restore'], 0.5), (CI['restore_health'], 0.5), (CI['kind_potion'], 1.0))]  # 2 heal
    rows = [('0001C789', 0, 'Spell', 'Spell', 0, F['eligible'] | F['shown'], 0, None, (), None, None, None, None, None, None),
            ('000398F3', 0, 'Potion', 'Potion', 1, F['eligible'], -1, None, ((0, 0.36),), None, None, None, None, None, None),
            ('0003EADE', 0, 'Potion', 'Potion', 2, F['eligible'] | F['shown'], 1, None, ((0, 0.36),), None, None, None, None, None, None)]
    ctxs, decs = {}, []
    launch = '20261206-100000'
    seq = 0

    def moment(cid, need, out, row, name):
        nonlocal seq
        seq += 1
        utc = f'2026-12-06 10:{cid // 60:02d}:{cid % 60:02d}.000'
        ctxs[(launch, cid)] = {'utc': utc, 'seg': 0, 'id': cid, 'rows': list(rows), 'menu': None, 'why': 'onset',
                               'need': {NI[n]: v for n, v in need.items()}, 'in': {}}
        d = dict(synth_dec_defaults(), seq=seq, utc=utc, launch=launch, out=out, row=row, name=name,
                 form=rows[row][FORM] if row >= 0 else None, ctx=cid, build='0.24.59 (abc)', seg=0, add=[],
                 ctxkey=(launch, cid), char='FEFD1B039AC78799', list='LoreRim-5')
        decs.append(d)

    for i in range(8):
        moment(i, HYBRID, 'key' if i % 2 == 0 else 'nothing', 0 if i % 2 == 0 else -1, 'Firebolt' if i % 2 == 0 else None)
    for i in range(6):
        moment(100 + i, MID, 'key', 0, 'Firebolt')
    moment(200, HYBRID, 'key', 2, 'Potion of Restore Health')
    heads = [{'launch': launch, 'build': '0.24.59 (abc)', 'list': 'LoreRim-5'}]
    return {'cols': list(COLS), 'needs': list(NEEDS), 'cross': list(CROSS), 'caps': caps, 'heads': heads,
            'ctxs': ctxs, 'decs': decs, 'stats': {}, 'source': 'fake', 'sources': ['fake']}


def synth_dec_defaults():
    import v3load
    return dict(v3load.DEC_DEFAULTS, v=4, gen=1, open=[])


class World(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self._tmp.name)
        self.dump = write_dump(self.dir / 'Huginn_All.csv')
        self.scen = write_csv(self.dir / 'scenarios.csv', SCENARIO_HEAD, SCENARIOS)
        self.items = synth.read_dump(self.dump)
        self.pools = synth.item_pools(self.items)
        self.scenarios = synth.read_scenarios(self.scen, pools=self.pools)

    def tearDown(self):
        self._tmp.cleanup()

    def gen(self, **kw):
        D = fake_log()
        kw.setdefault('min_contexts', 1)
        return D, synth.generate(D, self.scenarios, self.items, **kw)


# ---------------------------------------------------------------------------
class ScenarioFile(unittest.TestCase):
    def test_shipped_file_parses(self):
        sc = synth.read_scenarios()          # docs/architecture/9-data/buff-scenarios.csv
        active = [s for s in sc if s['status'] == 'active']
        self.assertGreaterEqual(len(active), 30)
        for s in active:
            self.assertTrue(20 <= s['budget'] <= 50 or s['budget'] in (15.0,), (s['id'], s['budget']))
            for n in synth.condition_needs(s['condition']):
                self.assertNotIn(n, synth.DEFERRED_NEEDS, s['id'])
        ids = {s['id'] for s in sc}
        for must in ('MF_matched_buff', 'MM_onset', 'MM_marksman_far'):   # the two rules the review asked for
            self.assertIn(must, ids)
        self.assertEqual({s['status'] for s in sc if s['id'] == 'SI_sneak_invisibility'}, {'deferred'})
        groups = {s['group'] for s in active}
        self.assertTrue({'onset', 'boss', 'midfight', 'calm', 'mismatch', 'situation', 'poison', 'resist', 'cure',
                         'vital'} <= groups)

    def test_deferred_list_is_the_game_s(self):
        src = (REPO / 'src' / 'core' / 'NeedEvaluator.cpp').read_text(encoding='utf-8')
        found = set(re.findall(r'case N::(\w+):\s*return 0\.0f;\s*//\s*deferred', src))
        self.assertEqual(found, set(synth.DEFERRED_NEEDS))

    def test_conditions(self):
        cond = synth.parse_condition('in_combat>=0.5; max(enemy_far, mounted) >= 0.5; @spell<0.5; min(a,b)>0.1')
        self.assertTrue(synth.holds(cond, {'in_combat': 1, 'mounted': 0.7, 'a': 0.2, 'b': 0.3}))
        self.assertFalse(synth.holds(cond, {'in_combat': 1, 'mounted': 0.7, 'a': 0.2, 'b': 0.3, 'loadout_illusion': 1}))
        self.assertFalse(synth.holds(cond, {'in_combat': 1, 'a': 0.2, 'b': 0.3}))       # neither far nor mounted
        self.assertFalse(synth.holds(cond, {'in_combat': 1, 'mounted': 1, 'a': 0.05, 'b': 0.3}))
        self.assertTrue(synth.holds([], {}))
        with self.assertRaises(ValueError):
            synth.parse_condition('in_combat => 0.5')

    def refuse(self, row, text):
        with tempfile.TemporaryDirectory() as d:
            p = write_csv(Path(d) / 's.csv', SCENARIO_HEAD, [row])
            with self.assertRaisesRegex(ValueError, text):
                synth.read_scenarios(p)

    def test_refusals(self):
        base = list(SCENARIOS[0])
        self.refuse(base[:3] + ['no_such_need>=0.5'] + base[4:], 'not in needs.csv')
        self.refuse(base[:3] + ['sneak_detected>=0.5'] + base[4:], 'deferred')
        self.refuse(base[:2] + ['maybe'] + base[3:], 'status')
        self.refuse(base[:6] + ['real'] + base[7:], 'outcome pick')                  # real on outcome any
        self.refuse(base[:6] + ['pick:x'] + base[7:], 'names no inserted role')
        self.refuse(base[:5] + ['t=potion:fortify_skill'] + base[6:], 'not a specific column')   # a family
        self.refuse(base[:8] + ['0'] + base[9:], 'budget')
        # a deferred need is fine in a deferred scenario
        with tempfile.TemporaryDirectory() as d:
            p = write_csv(Path(d) / 's.csv', SCENARIO_HEAD, [SCENARIOS[3]])
            self.assertEqual(synth.read_scenarios(p)[0]['status'], 'deferred')

    def test_no_items_in_the_dump(self):
        row = ['T', 'g', 'active', 'in_combat>=0.5', 'any', 't=potion:fortify_skill_smithing', 'pick:t', '', '20', '']
        with tempfile.TemporaryDirectory() as d:
            p = write_csv(Path(d) / 's.csv', SCENARIO_HEAD, [row])
            with self.assertRaisesRegex(ValueError, 'no_items'):
                synth.read_scenarios(p, pools={})


class SkillMatchesHand(unittest.TestCase):
    FD = {'fortify_skill': 1, 'fortify_skill_destruction': 1}
    F1H = {'fortify_skill': 0.76, 'fortify_skill_one_handed': 0.76}
    MARKSMAN = {'fortify_skill': 0.88, 'fortify_skill_archery': 0.88}
    BLOCK = {'fortify_skill_block': 1}
    UNARMED = {'fortify_combat': 0.7, 'fortify_combat_unarmed': 0.7}
    WELKYND = {'fortify_skill_destruction': 1, 'fortify_skill_restoration': 1, 'fortify_skill_conjuration': 1}

    def test_two_hands_sword_and_destruction(self):
        need = {'loadout_one_handed': 1, 'loadout_destruction': 1, 'in_combat': 1}
        self.assertEqual(synth.skill_matches_hand(self.FD, need), 1.0)
        self.assertEqual(synth.skill_matches_hand(self.F1H, need), 1.0)
        self.assertEqual(synth.skill_matches_hand(self.MARKSMAN, need), 0.0)
        self.assertEqual(synth.skill_matches_hand(self.BLOCK, need), 0.0)

    def test_one_hand(self):
        need = {'loadout_destruction': 1}
        self.assertEqual(synth.skill_matches_hand(self.FD, need), 1.0)
        self.assertEqual(synth.skill_matches_hand(self.F1H, need), 0.0)
        self.assertEqual(synth.skill_matches_hand(self.WELKYND, need), 1.0)    # any matched column
        self.assertEqual(synth.skill_matches_hand(self.BLOCK, {'loadout_shield': 1}), 1.0)
        self.assertEqual(synth.skill_matches_hand(self.MARKSMAN, {'loadout_archery': 1}), 1.0)
        self.assertEqual(synth.skill_matches_hand(self.UNARMED, {'hands_empty': 1}), 1.0)

    def test_nothing_matches(self):
        self.assertEqual(synth.skill_matches_hand(self.FD, {}), 0.0)
        self.assertEqual(synth.skill_matches_hand(self.FD, {'loadout_destruction': 0.4}), 0.0)   # below HAND_ON
        # a staff and the quarterstaff match nothing (open decision, module docstring)
        for n in ('loadout_staff', 'loadout_quarterstaff'):
            for cap in (self.FD, self.F1H, {'fortify_skill_two_handed': 1}):
                self.assertEqual(synth.skill_matches_hand(cap, {n: 1}), 0.0)
        # family column alone is not a match
        self.assertEqual(synth.skill_matches_hand({'fortify_skill': 1}, {'loadout_destruction': 1}), 0.0)

    def test_narcotic_matches_nothing(self):
        # LoreRim's Skooma (game 0.24.66): weapon-skill and unarmed fortifies, and a drug
        skooma = {'fortify_skill': 0.5, 'fortify_skill_one_handed': 0.5, 'fortify_skill_two_handed': 0.5,
                  'fortify_combat': 0.4, 'fortify_combat_unarmed': 0.4, 'narcotic': 1}
        for n in ('loadout_one_handed', 'loadout_two_handed', 'hands_empty'):
            self.assertEqual(synth.skill_matches_hand(skooma, {n: 1}), 0.0)
        self.assertEqual(synth.skill_matches_hand(self.F1H, {'loadout_one_handed': 1}), 1.0)
        self.assertEqual(synth.skill_matches_hand(dict(self.F1H, narcotic=1), {'loadout_one_handed': 1}), 0.0)

    def test_annotate_real_rows(self):
        D = fake_log()
        D['cross'].append(synth.CROSS)
        n = synth.annotate_real(D, len(D['cross']) - 1)
        # the real Fortify Destruction potion in every destruction moment (15), nothing else
        self.assertEqual(n, 15)
        for c in D['ctxs'].values():
            fd = c['rows'][1]
            self.assertIn((len(D['cross']) - 1, 1.0), fd[X])
            self.assertNotIn(len(D['cross']) - 1, [i for i, _ in c['rows'][0][X]])   # a spell: not written


class Pools(World):
    def test_pure_playable_valued(self):
        self.assertEqual(self.pools[('Potion', 'fortify_skill_destruction')], ['000398EE', '000398F3'])
        self.assertEqual(self.pools[('Potion', 'fortify_skill_archery')], ['0003994E'])     # no phial
        self.assertNotIn('0B20E802', sum(self.pools.values(), []))                          # no Welkynd
        self.assertEqual(self.pools[('Poison', 'damage_health_poison')], ['00073F33'])


class Generate(World):
    def by(self, doc, sid):
        return [d for d in doc['decs'] if d['synthetic'] == sid]

    def test_weights_sum_to_the_budget(self):
        _, doc = self.gen()
        rep = {r['id']: r for r in doc['report']}
        for sid, budget in (('T_onset', 6.0), ('T_mid', 4.0)):
            ds = self.by(doc, sid)
            self.assertTrue(ds)
            self.assertAlmostEqual(sum(d['w'] for d in ds), budget, places=12)
            self.assertAlmostEqual(rep[sid]['total'], budget, places=12)
        # T_mismatch asks 30 of 4 picks at fight start: each weighs the cap (1), and the report says so
        ds = self.by(doc, 'T_mismatch')
        self.assertEqual([d['w'] for d in ds], [1.0] * len(ds))
        self.assertIn('not reached', rep['T_mismatch']['why'])
        # no cap: the budget, spread
        _, doc = self.gen(max_weight=None)
        self.assertAlmostEqual(sum(d['w'] for d in self.by(doc, 'T_mismatch')), 30.0, places=12)
        self.assertEqual(rep['T_deferred']['used'], 0)

    def test_max_per_scenario(self):
        _, doc = self.gen(max_per=3, max_weight=None)
        self.assertEqual(len(self.by(doc, 'T_onset')), 3)
        self.assertAlmostEqual(sum(d['w'] for d in self.by(doc, 'T_onset')), 6.0, places=12)

    def test_deterministic(self):
        _, a = self.gen(seed=7, max_per=3)
        _, b = self.gen(seed=7, max_per=3)
        self.assertEqual(pickle.dumps(a, protocol=5), pickle.dumps(b, protocol=5))
        _, c = self.gen(seed=8, max_per=3)
        self.assertNotEqual(pickle.dumps(a, protocol=5), pickle.dumps(c, protocol=5))

    def smh(self, doc, row):
        cx = doc['cross'].index(synth.CROSS)
        return dict(row[X]).get(cx, 0.0)

    def test_mismatched_is_never_the_pick(self):
        _, doc = self.gen(max_weight=None)
        hand_cols = set(synth.HAND_SKILL.values())
        checked = 0
        for d in doc['decs']:
            rows = doc['ctxs'][d['skey']]['rows']
            ch = rows[d['row']]
            capn = {doc['cols'][j]: v for j, v in doc['caps'][ch[CAP]]}
            if ch[FLAGS] & SYN_ROW and hand_cols & {c for c, v in capn.items() if v > 0}:
                self.assertEqual(self.smh(doc, ch), 1.0, d['synthetic'])
                checked += 1
            for role, (fid, name, col) in d['synth_items'].items():
                if col in hand_cols and d['synthetic'] in ('T_mismatch',):
                    self.assertNotEqual(ch[FORM], fid)
        self.assertGreater(checked, 0)
        # every inserted mismatched distractor reads 0, the matched target 1
        for d in self.by(doc, 'T_onset'):
            rows = doc['ctxs'][d['skey']]['rows']
            ins = [r for r in rows if r[FLAGS] & SYN_ROW]
            self.assertEqual(len(ins), 3)
            self.assertEqual([self.smh(doc, r) for r in ins], [1.0, 0.0, 0.0])
            self.assertEqual(d['synth_items']['t'][2], 'fortify_skill_destruction')
            self.assertNotIn(d['synth_items']['d1'][2], ('fortify_skill_destruction', 'fortify_skill_one_handed'))
            self.assertNotEqual(d['synth_items']['d1'][2], d['synth_items']['d2'][2])

    def test_pick_label(self):
        D, doc = self.gen()
        for d in self.by(doc, 'T_onset'):
            rows = doc['ctxs'][d['skey']]['rows']
            ch = rows[d['row']]
            self.assertTrue(ch[FLAGS] & SYN_ROW)
            self.assertEqual(d['out'], 'key')
            self.assertEqual(ch[FORM], d['form'])
            # the real Fortify Destruction potion is the same answer: out of the set
            self.assertEqual([r[FORM] for r in rows if not r[FLAGS] & SYN_ROW], ['0001C789', '0003EADE'])
        # the moment whose real pick was a heal (skip_real restore_health) is not used
        self.assertNotIn(200, [doc['ctxs'][d['skey']]['src'][1] for d in self.by(doc, 'T_onset')])

    def test_real_label_keeps_the_real_pick(self):
        D, doc = self.gen()
        ds = self.by(doc, 'T_mid')
        self.assertEqual(len(ds), 6)
        for d in ds:
            rows = doc['ctxs'][d['skey']]['rows']
            self.assertEqual(rows[d['row']][FORM], '0001C789')       # the real spell
            self.assertEqual(d['out'], 'key')
            ins = [r for r in rows if r[FLAGS] & SYN_ROW]
            self.assertEqual(len(ins), 1)
            self.assertEqual(self.smh(doc, ins[0]), 1.0)              # matched, still not the pick
        # T_mismatch reads picks only: the 4 fight starts with a spell picked (not the heal: no
        # inserted column there, so it is kept)
        self.assertEqual(sorted(doc['ctxs'][d['skey']]['src'][1] for d in self.by(doc, 'T_mismatch')), [0, 2, 4, 6, 200])

    def test_logged_cap_is_preferred(self):
        D, doc = self.gen()
        # 000398F3 is logged (cap 1 of the fake log): an inserted Good Fortify Destruction reads it
        for d in self.by(doc, 'T_onset'):
            rows = doc['ctxs'][d['skey']]['rows']
            r = rows[d['row']]
            capn = {doc['cols'][j]: v for j, v in doc['caps'][r[CAP]]}
            if r[FORM] == '000398F3':
                self.assertNotIn('delivery_self', capn)               # the log's, not the dump's
            else:
                self.assertIn('delivery_self', capn)
        self.assertEqual(doc['cap_check'], {'graded otherwise': 1})
        _, doc2 = self.gen(log_caps_since='0.25.0')                    # no build that recent: the dump
        self.assertEqual(doc2['cap_check'], {})


class MergeAndFit(World):
    def merged(self, cross_real=True, **kw):
        _, doc = self.gen(**kw)
        doc = pickle.loads(pickle.dumps(doc))                          # as read back from synth.pkl
        D = fake_log()
        D['cols'] = ['kind_potion'] + [c for c in D['cols'] if c != 'kind_potion']   # other indices: by name
        remap = {COLS.index('kind_potion'): 0}
        for j, c in enumerate(COLS):
            remap.setdefault(j, D['cols'].index(c))
        D['caps'] = [tuple(sorted((remap[j], v) for j, v in c)) for c in D['caps']]
        line = synth.merge(D, doc, cross_real=cross_real)
        synth.prepare(D)
        return D, doc, line

    def test_merge_by_name(self):
        D, doc, line = self.merged()
        self.assertIn(f'merged {len(doc["decs"])} synthetic decisions', line)
        syn = [d for d in D['decs'] if d.get('synthetic')]
        self.assertEqual(len(syn), len(doc['decs']))
        for d in syn:
            self.assertTrue(isinstance(d['ctxkey'][1], str) and d['ctxkey'][1].startswith('syn:'))
            sd = next(x for x in doc['decs'] if x['skey'] == d['skey'])
            a = doc['ctxs'][sd['skey']]['rows'][sd['row']]
            b = d['chosen']
            self.assertEqual(a[FORM], b[FORM])
            capa = {doc['cols'][j]: v for j, v in doc['caps'][a[CAP]]}
            capb = {D['cols'][j]: v for j, v in D['caps'][b[CAP]]}
            self.assertEqual(capa, capb)
            xa = {doc['cross'][i]: v for i, v in a[X]}
            xb = {D['cross'][i]: v for i, v in b[X]}
            self.assertEqual(xa, xb)
        self.assertIn(synth.CROSS, D['cols'])
        self.assertIn(synth.CROSS, D['cross'])
        with self.assertRaisesRegex(ValueError, 'already'):
            synth.merge(D, doc)

    def test_cross_real(self):
        D, _, line = self.merged()
        self.assertIn('written on 15 real rows', line)
        D2, _, line = self.merged(cross_real=False)
        self.assertIn('written on 0 real rows', line)

    def test_cross_real_per_log_segment(self):
        # a log from 0.24.65 on carries skill_matches_hand; an older one loaded beside it does
        # not, and the union of names (D['cross']) holds it: annotate the older log's rows only
        _, doc = self.gen()
        doc = pickle.loads(pickle.dumps(doc))
        D = fake_log()
        keys = sorted(D['ctxs'])
        newer = set(keys[::2])
        for k in newer:
            D['ctxs'][k]['seg'] = 1
        for d in D['decs']:
            if d.get('ctxkey') in newer:
                d['seg'] = 1
        older_cross = list(D['cross'])
        D['cross'].append(synth.CROSS)
        D['heads'] = [{'launch': '20261206-100000', 'cross': older_cross},
                      {'launch': '20261206-100000', 'cross': list(D['cross'])}]
        line = synth.merge(D, doc)
        ix = D['cross'].index(synth.CROSS)
        marked = {k for k, c in D['ctxs'].items()
                  if not str(k[1]).startswith('syn:') and any(i == ix for r in c['rows'] for i, _ in r[X])}
        self.assertEqual(marked, set(keys) - newer)
        self.assertIn(f'written on {len(marked)} real rows', line)
        self.assertIn('(in 1 of 2 log segments)', line)
        # every head carries it: nothing written, as before
        D2 = fake_log()
        D2['cross'].append(synth.CROSS)
        D2['heads'] = [{'launch': '20261206-100000', 'cross': list(D2['cross'])}]
        line2 = synth.merge(D2, pickle.loads(pickle.dumps(doc)))
        self.assertIn('written on 0 real rows (the log carries it already)', line2)
        self.assertEqual(synth.segments_without({'cross': []}), None)       # no head list: the union rule

    def test_build_reads_weights_flags_and_no_b(self):
        D, doc, _ = self.merged()
        S = fitlib.build(D, include_nothing=False)
        self.assertIn('W', S)
        syn = S['SYN']
        self.assertEqual(int(syn.sum()), len(doc['decs']))
        self.assertAlmostEqual(float(S['W'][syn].sum()), sum(d['w'] for d in doc['decs']), places=9)
        self.assertTrue((S['W'][~syn] == 1).all())
        self.assertTrue((S['INHA'][syn] == 0).all())
        self.assertFalse(S['BOFF'][~syn].any())
        self.assertTrue((S['BOFF'][syn] == S['MASK'][syn]).all())       # no b on any row of theirs
        # every inserted row made it into the set (none collapsed onto a carried form)
        self.assertEqual(sum(int(r[FLAGS] & SYN_ROW > 0) for d in D['decs'] if d.get('synthetic') for r in d['rows']),
                         sum(len(d['synth_items']) for d in doc['decs']))
        self.assertEqual([m.get('synthetic') for m in S['meta']], [d.get('synthetic') for d in
                                                                    sorted((d for d in D['decs'] if d['out'] != 'nothing'),
                                                                           key=lambda d: (d['launch'], d['seq']))])
        # the synthetic picks are not anybody's "recent" pick
        D0 = synth.prepare(fake_log())
        S0 = fitlib.build(D0, include_nothing=False)
        self.assertTrue(np.array_equal(S['REC'][~syn], S0['REC']))
        # the real decisions' data are the log's
        for k in ('N', 'Y', 'OUT', 'LA'):
            self.assertTrue(np.array_equal(S[k][~syn], S0[k]), k)

    def test_fit_learns_the_cross_feature_from_the_rules(self):
        D, doc, _ = self.merged(max_weight=None)
        S = fitlib.build(D, include_nothing=False)
        obv = fitlib.obvious_pairs(S['needs'], S['cols'])
        M = fitlib.Model(S, obvious=obv)
        p = fitlib.fit(M, S, maxiter=200)
        th = M.unpack(p)['theta']
        k, j = S['needs'].index('combat_onset'), S['cols'].index(synth.CROSS)
        self.assertGreater(th[k, j], 0.05)
        # b: only the real picks move it (the synthetic picks of the inserted potions do not)
        b = M.unpack(p)['b']
        for f in ('000398EE', '0003994E', '000398AC', '00039956'):    # inserted only, never in the log
            if f in S['items']:
                self.assertEqual(b[S['items'][f]], 0.0, f)
        # evaluated: none of the synthetic decisions
        res = fitlib.evaluate(M, S, p)
        for r, s in zip(res, S['SYN']):
            self.assertEqual(r.get('synthetic', False), bool(s))
            if s:
                self.assertNotIn('full_hit8', r)

    def test_bounds_on_by_default_with_synthetic(self):
        """fitlib's weight bounds (bounds.csv): on by default once synthetic decisions are merged:
        the fortify_skill family column pinned at 0 for every need, every buff weight >= 0, the
        fight-timing lift on skill_matches_hand; HUGINN_FIT_BOUNDS=off fits as before."""
        D, doc, _ = self.merged(max_weight=None)
        S = fitlib.build(D, include_nothing=False)
        obv = fitlib.obvious_pairs(S['needs'], S['cols'])
        old = os.environ.pop('HUGINN_FIT_BOUNDS', None)
        try:
            M = fitlib.Model(S, obvious=obv)
            os.environ['HUGINN_FIT_BOUNDS'] = 'off'
            Moff = fitlib.Model(S, obvious=obv)
        finally:
            os.environ.pop('HUGINN_FIT_BOUNDS', None)
            if old is not None:
                os.environ['HUGINN_FIT_BOUNDS'] = old
        self.assertIsNotNone(M.lo)
        self.assertIsNone(Moff.lo)
        p = fitlib.fit(M, S, maxiter=200)
        th = M.unpack(p)['theta']
        fam = S['cols'].index('fortify_skill')
        self.assertTrue((th[:, fam] == 0.0).all())
        self.assertEqual(M.theta0[S['needs'].index('combat_onset'), fam], 0.0)    # its obvious pair withdrawn
        bounded = np.isfinite(M.lo) & (M.lo != M.hi)
        buff = [j for j, c in enumerate(S['cols']) if c.startswith('fortify_skill_') or c == synth.CROSS]
        self.assertTrue(bounded[:, buff].all())
        self.assertGreaterEqual(th[bounded].min(), 0.0)
        self.assertFalse(bounded[:, [S['cols'].index(c) for c in ('restore_health', 'kind_potion')]].any())
        self.assertGreater(th[S['needs'].index('combat_onset'), S['cols'].index(synth.CROSS)], 0.05)
        poff = fitlib.fit(Moff, S, maxiter=200)
        Mfree = fitlib.Model(S, obvious=obv, bounds=False)
        self.assertTrue(np.array_equal(poff, fitlib.fit(Mfree, S, maxiter=200)))
        self.assertFalse(np.array_equal(poff, p))


class CommonLoad(World):
    def test_env_merges_and_absent_does_not(self):
        D = fake_log()
        _, doc = self.gen()
        with open(self.dir / 'v3.pkl', 'wb') as f:
            pickle.dump(D, f)
        synth.write(doc, self.dir / 'synth.pkl')
        old = {k: os.environ.get(k) for k in ('HUGINN_FIT_WORK', 'HUGINN_FIT_SYNTH')}
        try:
            os.environ['HUGINN_FIT_WORK'] = str(self.dir)
            os.environ.pop('HUGINN_FIT_SYNTH', None)
            plain = common.load()
            self.assertFalse(any(d.get('synthetic') for d in plain['decs']))
            self.assertNotIn(synth.CROSS, plain['cross'])
            os.environ['HUGINN_FIT_SYNTH'] = str(self.dir / 'synth.pkl')
            err = io.StringIO()
            from contextlib import redirect_stderr
            with redirect_stderr(err):
                both = common.load()
            self.assertIn('synth: merged', err.getvalue())
            self.assertEqual(sum(bool(d.get('synthetic')) for d in both['decs']), len(doc['decs']))
            for d in both['decs']:
                self.assertIs(d['chosen'], d['rows'][d['row']] if d['row'] >= 0 else None)
        finally:
            for k, v in old.items():
                if v is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = v

    def test_main_writes_pickle_and_report(self):
        D = fake_log()
        with open(self.dir / 'v3.pkl', 'wb') as f:
            pickle.dump(D, f)
        out = self.dir / 'syn.pkl'
        buf = io.StringIO()
        from contextlib import redirect_stdout
        with redirect_stdout(buf):
            doc = synth.main(['--pkl', str(self.dir / 'v3.pkl'), '--dump', str(self.dump), '--scenarios', str(self.scen),
                              '--out', str(out), '--min-contexts', '1'])
        self.assertTrue(out.exists() and (self.dir / 'syn_report.txt').exists())
        self.assertIn('T_onset', buf.getvalue())
        with open(out, 'rb') as f:
            self.assertEqual(len(pickle.load(f)['decs']), len(doc['decs']))


if __name__ == '__main__':
    result = unittest.main(exit=False, verbosity=2).result
    sys.exit(0 if result.wasSuccessful() else 1)
