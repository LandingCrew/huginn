"""Step 3: missed opportunities against the baseline on the honest yardstick's own results, paired
by decision (the real picks only), with the launch-bootstrap interval of the difference.

usage: python compare.py <work dir of run_honest.py> [--weights 0.03 0.1 0.3]

Reads each configuration's honest.py caches (honest_w<w>/honest_cache_{cv,online}_picks_*.pkl:
the results lists honest.py fits and keeps; this script fits nothing). A missed configuration's
lists carry stubs for its missed-opportunity decisions (never evaluated); they are dropped, and
the rest is checked to be the baseline's decisions in the baseline's order. Reported per weight
and method (CV (all): grouped 10-fold; online: train-on-past, the honest one; CV (online): CV on
the decisions the online replay tested): each yardstick metric's level for the weight and the
baseline, and weight - baseline with its 95% interval (fitlib.yardstick, bootstrap over launches).
"""
import argparse
import pickle
import sys
from pathlib import Path

HERE = Path(__file__).resolve()
sys.path.insert(0, str(HERE.parents[3] / 'tools' / 'fit'))
import fitlib   # noqa: E402


def load_cache(d, kind):
    fs = sorted(Path(d).glob(f'honest_cache_{kind}_picks_*.pkl'))
    if not fs:
        return None
    # honest.py's own caches in the work directory run_honest.py made (as honest.py itself loads them)
    with open(fs[-1], 'rb') as f:
        v = pickle.load(f)
    return v[0] if kind == 'online' else v


def real_mask(cv):
    """The real decisions of a configuration: its CV list carries a stub (out 'missed') for each
    missed opportunity; the online list, aligned with it, carries None there."""
    return [r is None or r.get('out') != 'missed' for r in cv]


def real_only(res, mask):
    return [r for r, k in zip(res, mask) if k]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('work')
    ap.add_argument('--weights', nargs='+', type=float, default=[0.03, 0.1, 0.3])
    ap.add_argument('--out', default='compare.txt')
    a = ap.parse_args()
    base = Path(a.work)
    b = {k: load_cache(base / 'honest_w0', k) for k in ('cv', 'online')}
    lines = []

    def P(x=''):
        print(x, flush=True)
        lines.append(x)

    tested = None
    if b['online'] is not None:
        tested = [r is not None for r in b['online']]
    for w in a.weights:
        d = base / f'honest_w{w:g}'
        for kind, meth in (('cv', 'CV (all)'), ('cv', 'CV (online)'), ('online', 'online')):
            if b[kind] is None:
                P(f'w={w:g} {meth}: the baseline has no {kind} results yet')
                continue
            m = load_cache(d, kind)
            mcv = load_cache(d, 'cv')
            if m is None or mcv is None:
                P(f'w={w:g} {meth}: no {kind} results yet')
                continue
            m = real_only(m, real_mask(mcv))
            if len(m) != len(b[kind]) or any((x or {}).get('out') != (y or {}).get('out')
                                            for x, y in zip(m, b[kind]) if x is not None and y is not None):
                P(f'w={w:g} {meth}: NOT ALIGNED with the baseline ({len(m)} vs {len(b[kind])})')
                continue
            keep = tested if meth == 'CV (online)' else None
            if meth == 'CV (online)' and keep is None:
                continue
            ys = fitlib.yardstick(m, b[kind], keep=keep)
            P(f'-- w={w:g}  {meth}: missed - baseline (95% launch-bootstrap CI), n')
            for met, (ma, mb, dd, lo, hi, n) in ys.items():
                if met == 'page NLL':
                    P(f'    {met:16} {ma:7.4f} vs {mb:7.4f}  {dd:+.4f} [{lo:+.4f}, {hi:+.4f}]  {n}')
                else:
                    P(f'    {met:16} {ma * 100:6.2f}% vs {mb * 100:6.2f}%  {dd * 100:+.2f} [{lo * 100:+.2f}, {hi * 100:+.2f}]  {n}')
    (base / a.out).write_text('\n'.join(lines) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main()
