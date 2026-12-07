"""Tests for missed.py (missed-opportunity decisions, a prototype) and fitlib's reading of them:
off changes nothing; which episodes are missed (unanswered in every stretch, an answering item
on a key at the onset, not in use); the situation is the need alone; the real decisions' arrays,
items and folds are those without them; never evaluated; the weight bounds' auto ignores them;
the compact loss path against a brute-force reference and finite differences; a fit lowers the
need's pair and leaves the other needs' rows to the real data.

Run:  python tools/fit/test_missed.py     (exit 0 = pass; needs numpy)
"""
import copy
import io
import os
import pickle
import sys
import tempfile
import unittest
from contextlib import redirect_stderr
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(HERE))

import common   # noqa: E402
import fitlib   # noqa: E402
import missed   # noqa: E402
import v3load   # noqa: E402
from common import F, FORM   # noqa: E402

NEEDS = ['health_deficit', 'in_combat']
COLS = ['restore_health', 'damage', 'kind_potion', 'kind_spell']
CROSS = ['covered']
LAUNCHES = ['20261207-100000', '20261207-120000', '20261207-140000']

HEAL, HEAL2, FIRE, EQUIPPED = '0003EADE', '0003EADF', '0001C789', '00012FCD'


def rows(shown_heal=True):
    sh = F['eligible'] | F['shown']
    return [(HEAL, 0, 'Potion', 'Potion', 0, sh if shown_heal else F['eligible'], 0 if shown_heal else -1, None, (),
             None, None, None, None, None, None),
            (HEAL2, 0, 'Potion', 'Potion', 1, F['eligible'], -1, None, (), None, None, None, None, None, None),
            (FIRE, 0, 'Spell', 'Spell', 2, sh, 1, None, (), None, None, None, None, None, None),
            (EQUIPPED, 0, 'Spell', 'Spell', 2, sh | F['equipped'], 2, None, (), None, None, None, None, None, None)]


def fake_log():
    """Three launches. Each: real key picks (the heal in health moments, the fire spell in fights)
    and need episodes: E1 health_deficit unanswered (onset ctx with in_combat on too), E2 an
    in_combat episode unanswered over three stretches, E3 one whose first stretch was answered
    (no lap-0 record), E4 health_deficit unanswered with no heal on a key."""
    CI = {c: j for j, c in enumerate(COLS)}
    caps = [((CI['restore_health'], 0.5), (CI['kind_potion'], 1.0)),
            ((CI['restore_health'], 0.3), (CI['kind_potion'], 1.0)),
            ((CI['damage'], 1.0), (CI['kind_spell'], 1.0))]
    ctxs, decs = {}, []
    for li, launch in enumerate(LAUNCHES):
        seq = 0

        def ctx(cid, need, shown_heal=True):
            utc = f'2026-12-07 1{li}:{cid // 60:02d}:{cid % 60:02d}.000'
            ctxs[(launch, cid)] = {'utc': utc, 'seg': li, 'id': cid, 'rows': rows(shown_heal), 'menu': None,
                                   'why': 'onset', 'need': {NEEDS.index(n): v for n, v in need.items()}, 'in': {}}
            return utc

        def dec(cid, out, row=-1, ep=None):
            nonlocal seq
            seq += 1
            c = ctxs[(launch, cid)]
            d = dict(v3load.DEC_DEFAULTS, v=4, gen=1, open=[], seq=seq, utc=c['utc'], launch=launch, out=out, row=row,
                     name=('heal' if row in (0, 1) else 'fire') if row >= 0 else None,
                     form=c['rows'][row][FORM] if row >= 0 else None, ctx=cid, build='0.24.59 (abc)', seg=li, add=[],
                     ctxkey=(launch, cid), char='FEFD1B039AC78799', list='LoreRim-5', ep=ep)
            decs.append(d)

        def ep(need, why, lap, onset):
            return {'need': need, 'i': NEEDS.index(need), 'gi': NEEDS.index(need), 'durSec': 10.0, 'peak': 0.9,
                    'onset': onset, 'why': why, 'lap': lap, 'epSec': 10.0 * (lap + 1)}

        for i in range(4):
            ctx(i, {'health_deficit': 0.9})
            dec(i, 'key', 0)
            ctx(5 + i, {'in_combat': 1.0})
            dec(5 + i, 'key', 2)
        o1 = ctx(10, {'health_deficit': 0.8, 'in_combat': 1.0})                    # E1
        dec(10, 'nothing', ep=ep('health_deficit', 'end', 0, o1))
        o2 = ctx(20, {'in_combat': 1.0})                                           # E2
        dec(20, 'nothing', ep=ep('in_combat', 'lap', 0, o2))
        ctx(21, {'in_combat': 1.0})
        dec(21, 'nothing', ep=ep('in_combat', 'lap', 1, o2))
        ctx(22, {'in_combat': 1.0})
        dec(22, 'nothing', ep=ep('in_combat', 'end', 2, o2))
        o3 = ctx(30, {'in_combat': 1.0})                                           # E3
        ctx(31, {'in_combat': 1.0})
        dec(31, 'nothing', ep=ep('in_combat', 'end', 1, o3))
        o4 = ctx(40, {'health_deficit': 0.7}, shown_heal=False)                    # E4
        dec(40, 'nothing', ep=ep('health_deficit', 'end', 0, o4))
    heads = [{'launch': L, 'build': '0.24.59 (abc)', 'list': 'LoreRim-5'} for L in LAUNCHES]
    return {'cols': list(COLS), 'needs': list(NEEDS), 'cross': list(CROSS), 'caps': caps, 'heads': heads,
            'ctxs': ctxs, 'decs': decs, 'stats': {}, 'source': 'fake', 'sources': ['fake']}


def prepare(D):
    for d in D['decs']:
        c = D['ctxs'].get(d['ctxkey']) if d['ctxkey'] else None
        d['C'] = c
        d['rows'] = (c['rows'] if c else []) + d['add']
        d['chosen'] = d['rows'][d['row']] if 0 <= d['row'] < len(d['rows']) else None
    return D


def merged(w=0.5, u0=0.0):
    D = fake_log()
    line = missed.merge(D, w, u0)
    return prepare(D), line


class Env:
    def __init__(self, **kv):
        self.kv = kv

    def __enter__(self):
        self.old = {k: os.environ.get(k) for k in self.kv}
        for k, v in self.kv.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v

    def __exit__(self, *a):
        for k, v in self.old.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v


class Merge(unittest.TestCase):
    def test_which_episodes(self):
        D, line = merged()
        m = [d for d in D['decs'] if d.get('missed')]
        self.assertEqual(len(m), 2 * len(LAUNCHES), line)          # E1 and E2 per launch
        self.assertIn('merged 6 missed-opportunity decisions', line)
        self.assertIn('3 had no answering item on a key', line)    # E4
        for d in m:
            need = d['synthetic'].split(':', 1)[1]
            forms = [r[FORM] for r in d['rows']]
            self.assertEqual(d['C']['need'], {NEEDS.index(need): 0.8 if need == 'health_deficit' else 1.0})
            # on a key, not in use, answering the need: the shown heal for health, the fire spell for a fight
            self.assertEqual(forms, [HEAL] if need == 'health_deficit' else [FIRE])
            self.assertEqual(d['row'], -1)
            self.assertIsNone(d['chosen'])
            self.assertEqual(d['w'], 0.5)
        e2 = [d for d in m if d['synthetic'] == 'missed:in_combat']
        # placed at the end record (lap 2), its page the onset's (ctx 20)
        for d in e2:
            end = next(x for x in D['decs'] if x['out'] == 'nothing' and x['launch'] == d['launch']
                       and x['ep']['need'] == 'in_combat' and x['ep']['lap'] == 2)
            self.assertEqual(d['seq'], end['seq'])
            self.assertEqual(D['ctxs'][d['ctxkey']]['utc'], D['ctxs'][(d['launch'], 20)]['utc'])
        with self.assertRaisesRegex(ValueError, 'already'):
            missed.merge(D, 0.5)

    def test_weight_capped(self):
        D, _ = merged(w=5.0)
        self.assertTrue(all(d['w'] == missed.MAX_WEIGHT for d in D['decs'] if d.get('missed')))

    def test_env_off_and_on(self):
        with tempfile.TemporaryDirectory() as t:
            with open(Path(t) / 'v3.pkl', 'wb') as f:
                pickle.dump(fake_log(), f)
            for off in (None, '', '0'):
                with Env(HUGINN_FIT_WORK=t, HUGINN_FIT_MISSED=off, HUGINN_FIT_SYNTH=None):
                    D = common.load()
                self.assertFalse(any(d.get('missed') for d in D['decs']), off)
            with Env(HUGINN_FIT_WORK=t, HUGINN_FIT_MISSED='0.25', HUGINN_FIT_MISSED_U0='-1', HUGINN_FIT_SYNTH=None):
                err = io.StringIO()
                with redirect_stderr(err):
                    D = common.load()
            self.assertIn('missed: merged 6', err.getvalue())
            self.assertTrue(all(d['w'] == 0.25 and d['u0'] == -1.0 for d in D['decs'] if d.get('missed')))


class Build(unittest.TestCase):
    def setUp(self):
        self.S0 = fitlib.build(prepare(fake_log()), include_nothing=False)
        D, _ = merged(w=0.5, u0=-0.5)
        self.S = fitlib.build(D, include_nothing=False)

    def test_off_has_no_new_keys(self):
        for k in ('U0M', 'MISSED', 'SYN', 'W', 'BOFF'):
            self.assertNotIn(k, self.S0)

    def test_real_decisions_unchanged(self):
        S, S0 = self.S, self.S0
        m = S['MISSED']
        self.assertEqual(int(m.sum()), 6)
        self.assertTrue((S['SYN'] == m).all())
        self.assertEqual(S['items'], S0['items'])                 # b's layout unchanged
        for k in ('N', 'Y', 'OUT', 'LA', 'CAPID', 'ITEM', 'MASK', 'INHA', 'X', 'REC', 'COV', 'SLOT'):
            a, b = S[k][~m], S0[k]
            if a.ndim == 2 and a.shape[1] != b.shape[1]:
                a = a[:, :b.shape[1]]
            self.assertTrue(np.array_equal(a, b), k)
        self.assertTrue((S['W'][m] == 0.5).all() and (S['W'][~m] == 1).all())
        self.assertTrue((S['U0M'][m] == -0.5).all() and np.isneginf(S['U0M'][~m]).all())
        self.assertTrue((S['INHA'][m] == 0).all() and (S['REC'][m] == 0).all() and (S['Y'][m] == -1).all())
        self.assertTrue((S['BOFF'][m] == S['MASK'][m]).all())
        self.assertTrue(np.array_equal(fitlib.launch_folds(S, 3, 1), fitlib.launch_folds(S0, 3, 1)))

    def test_bounds_auto_ignores_missed(self):
        with Env(HUGINN_FIT_BOUNDS=None):
            self.assertIsNone(fitlib.bounds_on(self.S))
        with Env(HUGINN_FIT_BOUNDS='on'):
            self.assertIsNotNone(fitlib.bounds_on(self.S))
        S = dict(self.S)
        S['MISSED'] = np.zeros_like(S['MISSED'])                  # a synth.py decision: bounds on
        with Env(HUGINN_FIT_BOUNDS=None):
            self.assertIsNotNone(fitlib.bounds_on(S))

    def test_online_chunks_test_the_same_picks(self):
        real = np.where(~self.S['MISSED'])[0]
        a = [(len(tr), real.searchsorted(te).tolist()) for tr, te in fitlib.online_chunks(self.S, 2, 3)]
        b = [(len(tr), te.tolist()) for tr, te in fitlib.online_chunks(self.S0, 2, 3)]
        self.assertEqual([x[1] for x in a], [x[1] for x in b])
        self.assertTrue(all(x[0] >= y[0] for x, y in zip(a, b)))  # trained on the missed ones before


class Loss(unittest.TestCase):
    def setUp(self):
        D, _ = merged(w=0.5, u0=-0.5)
        S = fitlib.build(D, include_nothing=False)
        self.obv = fitlib.obvious_pairs(S['needs'], S['cols'])
        self.S, _ = fitlib.variant(S, self.obv, ['recent'])
        self.M = fitlib.Model(self.S, obvious=self.obv, outside=False)
        rng = np.random.default_rng(3)
        self.p = self.M.init() + rng.normal(0, 0.3, self.M.P)

    def reference(self, p):
        """The real decisions by the unchanged code on S without the missed ones, plus a direct
        sum over the missed ones: -w log(e^u0 / (e^u0 + sum_i e^{n_k theta_k . a_i}))."""
        S, M = self.S, self.M
        m = S['MISSED']
        f, *_ = M.loss(fitlib.subset(S, np.where(~m)[0]), p)
        th = M.theta_read(M.unpack(p)['theta'])
        for d in np.where(m)[0]:
            s = [S['N'][d] @ th @ S['CapMat'][S['CAPID'][d, r]] for r in range(S['R']) if S['MASK'][d, r]]
            u0 = S['U0M'][d]
            f -= S['W'][d] * (u0 - np.log(np.exp(u0) + np.exp(s).sum()))
        return f

    def test_against_reference(self):
        f, g, logp, P = self.M.loss(self.S, self.p)
        self.assertAlmostEqual(f, self.reference(self.p), places=9)
        self.assertEqual(logp.shape, (len(self.S['Y']),))

    def test_gradient(self):
        f, g, *_ = self.M.loss(self.S, self.p)
        rng = np.random.default_rng(5)
        for i in rng.choice(self.M.P, 25, replace=False):
            e = np.zeros(self.M.P); e[i] = 1e-6
            num = (self.M.loss(self.S, self.p + e)[0] - self.M.loss(self.S, self.p - e)[0]) / 2e-6
            self.assertAlmostEqual(g[i], num, places=4, msg=i)

    def test_theta_only_and_its_need_only(self):
        m = self.S['MISSED']
        S0 = fitlib.subset(self.S, np.where(~m)[0])
        _, g, *_ = self.M.loss(self.S, self.p)
        _, g0, *_ = self.M.loss(S0, self.p)
        d = g - g0
        a, b = self.M.off['theta']
        self.assertTrue((d[:a] == 0).all() and (d[b:] == 0).all())    # no b, kappa or feature moved
        dT = d[a:b].reshape(self.M.K, self.M.J)
        self.assertTrue((dT[len(NEEDS):] == 0).all())                 # the recent rows untouched
        cols = [j for j in range(self.M.J) if dT[:, j].any()]
        self.assertTrue(set(cols) <= {COLS.index(c) for c in COLS})
        self.assertGreater(dT[0, COLS.index('restore_health')], 0)    # health x restore pushed down
        self.assertGreater(dT[1, COLS.index('damage')], 0)            # in_combat x damage pushed down
        self.assertEqual(dT[0, COLS.index('damage')], 0)              # a heal's need row reads no spell
        self.assertEqual(dT[1, COLS.index('restore_health')], 0)

    def test_never_evaluated(self):
        res = fitlib.evaluate(self.M, self.S, self.p)
        for r, s in zip(res, self.S['MISSED']):
            self.assertEqual(r.get('synthetic', False), bool(s))
            if s:
                self.assertNotIn('full_hit8', r)

    def test_fit_lowers_the_pair(self):
        D0 = prepare(fake_log())
        S0, _ = fitlib.variant(fitlib.build(D0, include_nothing=False), self.obv, ['recent'])
        M0 = fitlib.Model(S0, obvious=self.obv, outside=False)
        p0 = fitlib.fit(M0, S0, maxiter=200)
        p1 = fitlib.fit(self.M, self.S, maxiter=200)
        t0, t1 = M0.unpack(p0)['theta'], self.M.unpack(p1)['theta']
        self.assertLess(t1[0, COLS.index('restore_health')], t0[0, COLS.index('restore_health')])
        self.assertLess(t1[1, COLS.index('damage')], t0[1, COLS.index('damage')])
        self.assertTrue(np.array_equal(M0.unpack(p0)['b'].shape, self.M.unpack(p1)['b'].shape))


if __name__ == '__main__':
    result = unittest.main(exit=False, verbosity=2).result
    sys.exit(0 if result.wasSuccessful() else 1)
