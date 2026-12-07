"""Step 3b: what missed opportunities do to the items that sat on a key unused, and to the
insurance items (restore health at full health).

usage: HUGINN_FIT_WORK=<work> python items.py [--weights 0 0.03 0.1 0.3] [--maxiter 400] [--top 12]

For each weight (0 = without missed opportunities): the spec `theta + b + recent_<family>` (the
live engine's, picks only: no outside option) fitted on every pick of the log plus, for w > 0,
the missed-opportunity decisions (missed.py at that weight). The dataset is built with the
nothing records in it (fitlib.build(include_nothing=True)), so the same item index and the same
need vectors serve every weight; the fit reads its picks and missed opportunities only, and the
nothing records are scored, never fitted.

Reported:
  - the item x need pairs most often on a key, unused, through an unanswered episode (measure.py's
    table): in those moments (the onset context of each unanswered episode of that need: its
    nothing record with ep.lap 0), the item's mu (row score: n^T Theta a + b, no menu cost) and its
    rank among every candidate of the moment (1 = first), mean over the moments, per weight;
  - the insurance check: restore-health items (cap restore_health > 0) in every logged moment
    (picks and nothing records) with health_deficit < 0.05 (full health), split by in_combat:
    mean mu, mean rank, and the share of moments whose rank got worse than at weight 0;
  - the fitted theta of the pairs that carry the missed opportunities (the need x column of the
    top needs).
"""
import argparse
import os
import sys
import time
import warnings
from collections import defaultdict
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve()
sys.path.insert(0, str(HERE.parents[3] / 'tools' / 'fit'))
import fitlib            # noqa: E402
from common import *     # noqa: E402,F401
import missed            # noqa: E402

SPEC_WITH = ['recent']


def fit_for(D_base, w, maxiter):
    import copy
    D = copy.copy(D_base)
    D['decs'] = list(D_base['decs'])
    D['ctxs'] = dict(D_base['ctxs'])
    if w > 0:
        line = missed.merge(D, w, 0.0)
        print(line, flush=True)
        for d in D['decs']:
            if d.get('missed'):
                c = D['ctxs'][d['ctxkey']]
                d['C'] = c; d['rows'] = list(c['rows']); d['chosen'] = None
    with warnings.catch_warnings():
        warnings.simplefilter('ignore')
        S = fitlib.build(D, include_nothing=True)
    obv = fitlib.obvious_pairs(S['needs'], S['cols'])
    Sv, ov = fitlib.variant(S, obv, SPEC_WITH)
    tr = np.where(Sv['OUT'] != 'nothing')[0]
    Str = fitlib.subset(Sv, tr)
    M = fitlib.Model(Str, obvious=ov, outside=False, nitems=len(S['items']))
    t0 = time.time()
    p = fitlib.fit(M, Str, maxiter=maxiter)
    print(f'w={w:g}: fit {time.time() - t0:.0f}s on {len(tr)} decisions', flush=True)
    keep = np.where(Sv['OUT'] == 'nothing')[0]
    keep = np.concatenate([keep, np.where((Sv['Y'] >= 0) & ~(Sv.get('SYN', np.zeros(len(Sv['Y']), bool))))[0]])
    Ssc = fitlib.subset(Sv, np.sort(keep))
    s, _, _ = M.scores(Ssc, p)
    return S, Sv, Ssc, s, M.unpack(p)['theta'], M


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--weights', nargs='+', type=float, default=[0.0, 0.03, 0.1, 0.3])
    ap.add_argument('--maxiter', type=int, default=400)
    ap.add_argument('--top', type=int, default=12)
    ap.add_argument('--out', default='items.txt')
    a = ap.parse_args()
    os.environ.pop('HUGINN_FIT_MISSED', None)
    D = load()
    names = {}
    for d in D['decs']:
        if d.get('form') and d.get('name'):
            names.setdefault(d['form'], d['name'])
    dump_names = {}
    try:
        sys.path.insert(0, str(HERE.parent))
        import measure
        dump_names = measure.names_from_dump(str(Path(os.path.expanduser('~')) / 'Documents/My Games/Skyrim.INI/SKSE/Huginn_All.csv'))
    except Exception as e:      # names only
        print('no dump names:', e)
    nm = lambda f: names.get(f) or dump_names.get(f) or f

    runs = {}
    for i, w in enumerate(a.weights):
        S_, Sv_, Ssc_, s_, th_, M_ = fit_for(D, w, a.maxiter)
        if i == 0:
            S0, Ssc0 = S_, Ssc_
        runs[w] = (None, None, {'meta': Ssc_['meta']}, s_, th_)   # keep the scores, not the datasets
        del S_, Sv_, Ssc_, M_
    needs, cols = S0['needs'], S0['cols']
    inv_items = {i: f for f, i in S0['items'].items()}
    # the scored set is the same decisions in the same order for every weight (the real ones)
    meta = Ssc0['meta']
    MASK = Ssc0['MASK']
    ITEM = Ssc0['ITEM']
    CapMat, CAPID = Ssc0['CapMat'], Ssc0['CAPID']
    for w, r in runs.items():
        assert len(r[2]['meta']) == len(meta) and all(x['ctxkey'] == y['ctxkey'] for x, y in zip(r[2]['meta'], meta))

    def ranks(s):
        sm = np.where(MASK, s, -np.inf)
        order = np.argsort(-sm, axis=1, kind='stable')
        rk = np.empty_like(order)
        rk[np.arange(len(sm))[:, None], order] = np.arange(sm.shape[1])[None, :]
        return rk + 1

    R = {w: ranks(r[3]) for w, r in runs.items()}
    out = open(work(a.out), 'w', encoding='utf-8')

    def P(*x):
        print(*x, flush=True)
        print(*x, file=out, flush=True)

    # -- the unused items: onset moments of unanswered episodes (nothing records, lap 0) ------
    pos = fitlib.obvious_pairs(needs, cols)
    pairs = defaultdict(set)
    for (k, j), sg in pos.items():
        if sg > 0:
            pairs[k].add(j)
    NI = {n: i for i, n in enumerate(needs)}
    moments = defaultdict(list)          # (form, need) -> [(decision index, row index)]
    for di, m in enumerate(meta):
        if m['out'] != 'nothing' or m['need_ep'] is None:
            continue
        k = m['need_ep']
        for ri in np.where(MASK[di])[0]:
            if not Ssc0['SLOT'][di, ri] >= 0:            # on a key (shown with a slot)
                continue
            cap = CapMat[CAPID[di, ri]]
            if any(cap[j] > 0 for j in pairs.get(k, ())):
                moments[(inv_items.get(int(ITEM[di, ri])), k)].append((di, ri))
    top = sorted(moments.items(), key=lambda kv: -len(kv[1]))[:a.top]
    P(f'== items on a key at the start of an unanswered stretch of a need they answer (nothing records; '
      f'mu = n^T Theta a + b; rank among every candidate, 1 = first; mean over the moments)')
    head = '  '.join(f'{"w=" + format(w, "g"):>15}' for w in a.weights)
    P(f'  {"item":30} {"need":22} {"n":>5}  {head}')
    for (f, k), lst in top:
        di = np.array([x[0] for x in lst]); ri = np.array([x[1] for x in lst])
        cells = []
        for w in a.weights:
            s = runs[w][3]
            cells.append(f'{s[di, ri].mean():+6.2f} r{R[w][di, ri].mean():6.1f}')
        P(f'  {nm(f)[:30]:30} {needs[k][:22]:22} {len(lst):5}  ' + '  '.join(f'{c:>15}' for c in cells))
    # pooled over every answering item on a key at an unanswered onset
    alld = np.array([x[0] for v in moments.values() for x in v]); allr = np.array([x[1] for v in moments.values() for x in v])
    P(f'  {"(all answering items on a key)":53} {len(alld):5}  ' + '  '.join(
        f'{runs[w][3][alld, allr].mean():+6.2f} r{R[w][alld, allr].mean():6.1f}'.rjust(15) for w in a.weights))
    top8 = {w: float((R[w][alld, allr] <= 8).mean()) for w in a.weights}
    P('  share of those rows in the top 8 of their moment: ' + ', '.join(f'w={w:g} {v:.1%}' for w, v in top8.items()))

    # -- the insurance check ---------------------------------------------------------------------
    jh = cols.index('restore_health')
    kh, kc = NI['health_deficit'], NI['in_combat']
    N0 = Ssc0['N']
    P('\n== insurance: restore-health items (cap restore_health > 0) at full health (health_deficit < 0.05)')
    for label, sel_ctx in (('in a fight (in_combat >= 0.5)', N0[:, kc] >= 0.5), ('out of a fight', N0[:, kc] < 0.5),
                           ('all', np.ones(len(N0), bool))):
        dsel = (N0[:, kh] < 0.05) & sel_ctx
        rows = np.argwhere(MASK & dsel[:, None] & (CapMat[CAPID][..., jh] > 0))
        if not len(rows):
            continue
        di, ri = rows[:, 0], rows[:, 1]
        base_rank = R[a.weights[0]][di, ri]
        cells = []
        for w in a.weights:
            s = runs[w][3][di, ri]; r = R[w][di, ri]
            cells.append(f'w={w:g}: mu {s.mean():+.3f} rank {r.mean():6.2f} top8 {np.mean(r <= 8):.1%} '
                         f'worse {np.mean(r > base_rank):.1%} better {np.mean(r < base_rank):.1%}')
        P(f'  {label}: {len(rows)} rows in {len(set(di.tolist()))} moments')
        for c in cells:
            P(f'    {c}')
    # mu of the heal with health low, for contrast (the need it answers on)
    P('\n== for contrast: restore-health items with health_deficit >= 0.5')
    dsel = N0[:, kh] >= 0.5
    rows = np.argwhere(MASK & dsel[:, None] & (CapMat[CAPID][..., jh] > 0))
    if len(rows):
        di, ri = rows[:, 0], rows[:, 1]
        for w in a.weights:
            s = runs[w][3][di, ri]; r = R[w][di, ri]
            P(f'    w={w:g}: {len(rows)} rows, mu {s.mean():+.3f} rank {r.mean():6.2f} top8 {np.mean(r <= 8):.1%}')
    # -- the theta pairs ------------------------------------------------------------------------
    P('\n== fitted theta on the pairs the missed opportunities read most (need x column), per weight')
    counts = defaultdict(int)
    for (f, k), lst in moments.items():
        counts[k] += len(lst)
    for k, _ in sorted(counts.items(), key=lambda x: -x[1])[:8]:
        for j in sorted(pairs[k]):
            if not any(abs(runs[w][4][k, j]) > 1e-9 for w in a.weights):
                continue
            P(f'  {needs[k][:22]:22} x {cols[j][:28]:28} ' + '  '.join(f'w={w:g} {runs[w][4][k, j]:+.3f}' for w in a.weights))
    # the picks the fit was trained on: in-sample hit@8 (not the honest number; honest.py is)
    P('\n== in-sample hit@8 of the real picks (not honest: honest.py gives the held-out numbers)')
    picks = np.array([i for i, m in enumerate(meta) if m['out'] != 'nothing'])
    Y = Ssc0['Y']
    for w in a.weights:
        r = R[w][picks, Y[picks]]
        P(f'  w={w:g}: hit@1 {np.mean(r <= 1):.3f} hit@8 {np.mean(r <= 8):.3f} over {len(picks)} picks')
    out.close()


if __name__ == '__main__':
    main()
