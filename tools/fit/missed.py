"""Missed opportunities (2026-12-07, a prototype): pseudo-decisions built from need episodes that
ended with nothing used while an item that answers the need was on a key.

The learner trains on picks only: a pick moves every item of its choice set, but a moment in
which the player uses nothing is logged (`nothing`) and never trained on. This module turns each
such episode into one weak "not this" for the items that sat on a key through it, on theta only.

    HUGINN_FIT_MISSED=<w>       the weight of one missed episode in the likelihood (a real pick
                                weighs 1). Unset, empty or 0 = off: nothing is merged, and every
                                array, loss, fold, chunk and data key is the one without it.
                                Capped at 1 (never more than a real pick).
    HUGINN_FIT_MISSED_U0=<u>    the outside option's fixed utility in those decisions (default 0:
                                "nothing" is as good as an item the need does not lift).

common.load() merges them when HUGINN_FIT_MISSED is set (after synth.py's, if any).

What one missed episode is (merge):
  - an episode of need k whose every stretch wrote a `nothing` record: its `end` record (the
    episode expired unanswered) and, since 0.23.51, a `lap` record for each earlier stretch
    (laps 0 .. m-1 for an end at lap m). An episode answered in any stretch is not missed. It is
    placed at the end record's seq (log order): online, it is known only once the episode ended.
  - the choice set: the rows of the episode's ONSET context (the lap-0 record's context: "a need
    started while the page showed an answer", the game's opportunity) that are on a key (shown),
    not in use (equipped), and answer k: cap(i) > 0 on a column that is a positive obvious pair
    of k (effects.csv). No such row: no decision.
  - the situation: the need vector with ONLY k on (its onset value): the evidence moves
    theta[k][.], never another need's row, so an item kept on a key while its own need is off
    (a heal potion at full health) is not touched by it. No recent_<family> (REC reads 0).
  - the outcome: the outside option, at the fixed utility u0 (U0M), never a parameter.
  - like synth.py's decisions: SYN (trained on, never evaluated: not in the folds' test sets,
    not in the online chunks' tests, not in A*'s temperature, not in the metrics), W (the
    weight), BOFF (no b read, no b moved), no menu cost. MISSED marks them, so the weight
    bounds' `auto` (bounds.csv) still follows synth.py's rule-labelled decisions only.
"""
import os
from collections import defaultdict

from common import CAP, F, FLAGS, FORM, UID

ENV = 'HUGINN_FIT_MISSED'
ENV_U0 = 'HUGINN_FIT_MISSED_U0'
MAX_WEIGHT = 1.0
SIMONRIM = 'simonrim-essentails'


def env_weight():
    """The weight HUGINN_FIT_MISSED asks for, or None (off)."""
    v = (os.environ.get(ENV) or '').strip()
    if not v:
        return None
    w = float(v)
    if not w > 0:
        return None
    return min(w, MAX_WEIGHT)


def env_u0():
    v = (os.environ.get(ENV_U0) or '').strip()
    return float(v) if v else 0.0


def positive_pairs(needs, cols):
    import fitlib
    out = defaultdict(set)
    for (k, j), s in fitlib.obvious_pairs(needs, cols).items():
        if s > 0:
            out[k].add(j)
    return out


def episodes(D):
    """{(launch, gen, need, onset): {lap: record}} over the real nothing records."""
    eps = defaultdict(dict)
    for d in D['decs']:
        if d['out'] != 'nothing' or d.get('synthetic') or d['list'] == SIMONRIM or not d.get('ep'):
            continue
        ep = d['ep']
        k = ep.get('gi')
        if k is None:
            continue
        eps[(d['launch'], d.get('gen', 1), k, ep.get('onset'))][int(ep.get('lap', 0) or 0)] = d
    return eps


def missed_episodes(D):
    """[(end record, onset record, need)]: the episodes no stretch of which was answered."""
    out = []
    for (L, g, k, onset), by_lap in episodes(D).items():
        ends = [d for d in by_lap.values() if (d['ep'].get('why') or 'end') == 'end']
        if len(ends) != 1:
            continue                    # still open at the log's end, or a stretch lost
        end = ends[0]
        m = int(end['ep'].get('lap', 0) or 0)
        if set(by_lap) != set(range(m + 1)):
            continue                    # an earlier stretch answered (no record), or one dropped
        out.append((end, by_lap[0], k))
    out.sort(key=lambda x: (x[0]['launch'], x[0]['seq']))
    return out


def merge(D, weight, u0=0.0):
    """Append the missed-opportunity decisions to D (v3load's dict, before common.load sets each
    decision's context and rows). Returns a summary line."""
    if any(d.get('missed') for d in D['decs']):
        raise ValueError('D already holds missed-opportunity decisions')
    w = min(float(weight), MAX_WEIGHT)
    pairs = positive_pairs(D['needs'], D['cols'])
    capd = {}

    def answers(r, k):
        cid = r[CAP]
        if cid is None or cid < 0:
            return False
        if cid not in capd:
            capd[cid] = dict(D['caps'][cid])
        c = capd[cid]
        return any(c.get(j, 0) > 0 for j in pairs.get(k, ()))

    n_ep = n_dec = n_rows = 0
    no_answer = no_ctx = 0
    by_need = defaultdict(int)
    new_decs = []
    for end, first, k in missed_episodes(D):
        n_ep += 1
        ctx = D['ctxs'].get(first['ctxkey']) if first.get('ctxkey') else None
        if ctx is None:
            no_ctx += 1
            continue
        nk = float(ctx['need'].get(k, 0.0))
        if nk <= 0:
            no_ctx += 1
            continue
        seen, rows = set(), []
        for r in ctx['rows'] + list(first.get('add') or []):
            fl = r[FLAGS]
            if not fl & F['shown'] or fl & F['equipped'] or (r[FORM], r[UID]) in seen or not answers(r, k):
                continue
            seen.add((r[FORM], r[UID]))
            rows.append(r)
        if not rows:
            no_answer += 1
            continue
        key = (end['launch'], f'missed:{end["seq"]}:{k}')
        nc = {kk: v for kk, v in ctx.items() if kk not in ('rows', 'need', 'in')}
        nc.update(rows=rows, need={k: nk}, why='missed', **{'in': {}})
        D['ctxs'][key] = nc
        nd = {kk: v for kk, v in end.items() if kk not in ('C', 'rows', 'chosen')}
        nd.update(out='missed', row=-1, form=None, name=None, ctxkey=key, add=[], open=[],
                  synthetic=f'missed:{D["needs"][k]}', missed=True, w=w, u0=float(u0))
        new_decs.append(nd)
        n_dec += 1
        n_rows += len(rows)
        by_need[D['needs'][k]] += 1
    D['decs'].extend(new_decs)
    top = ', '.join(f'{n} {c}' for n, c in sorted(by_need.items(), key=lambda x: -x[1])[:6])
    return (f'missed: merged {n_dec} missed-opportunity decisions (weight {w:g}, u0 {u0:g}, {n_rows} rows) from '
            f'{n_ep} episodes unanswered in every stretch ({no_answer} had no answering item on a key at the onset, '
            f'{no_ctx} no onset context); most: {top}')


def merge_from_env(D):
    """common.load's hook: merge when HUGINN_FIT_MISSED asks for it; returns the line or None."""
    w = env_weight()
    if w is None:
        return None
    return merge(D, w, env_u0())
