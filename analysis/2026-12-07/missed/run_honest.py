"""Step 3: the honest yardstick (tools/fit/honest.py) with and without missed opportunities, one
process per configuration, in parallel, at Idle priority, each in its own work directory (a hard
link to one v3.pkl), so their honest_picks.txt / .pkl do not collide.

usage: python run_honest.py <work dir holding v3.pkl> [--weights 0 0.03 0.1 0.3] [--every 20] [--threads 4]

Weight 0 is the baseline (HUGINN_FIT_MISSED unset). The spec is the live engine's
(`theta + b + recent_<family>`: engine B, 0.24.57). HUGINN_FIT_BOUNDS is left to auto, which is
off for every configuration here (no synth.py data; missed opportunities do not turn it on).
"""
import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

HONEST = Path(__file__).resolve().parents[3] / 'tools' / 'fit' / 'honest.py'
SPEC = 'theta + b + recent_<family>'
IDLE = 0x00000040     # IDLE_PRIORITY_CLASS


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('work')
    ap.add_argument('--weights', nargs='+', type=float, default=[0.0, 0.03, 0.1, 0.3])
    ap.add_argument('--every', type=int, default=20)
    ap.add_argument('--threads', type=int, default=4)
    a = ap.parse_args()
    base = Path(a.work).resolve()
    src = base / 'v3.pkl'
    procs = []
    for w in a.weights:
        d = base / f'honest_w{w:g}'
        d.mkdir(exist_ok=True)
        if not (d / 'v3.pkl').exists():
            os.link(src, d / 'v3.pkl')
        env = dict(os.environ, HUGINN_FIT_WORK=str(d), OMP_NUM_THREADS=str(a.threads),
                   OPENBLAS_NUM_THREADS=str(a.threads), MKL_NUM_THREADS=str(a.threads))
        env.pop('HUGINN_FIT_SYNTH', None)
        env.pop('HUGINN_FIT_BOUNDS', None)
        if w > 0:
            env['HUGINN_FIT_MISSED'] = f'{w:g}'
        else:
            env.pop('HUGINN_FIT_MISSED', None)
        log = open(d / 'run.log', 'w', encoding='utf-8')
        cmd = [sys.executable, str(HONEST), 'picks', '--spec', SPEC, '--every', str(a.every)]
        kw = {'creationflags': IDLE} if os.name == 'nt' else {}
        procs.append((w, subprocess.Popen(cmd, cwd=d, env=env, stdout=log, stderr=subprocess.STDOUT, **kw), log, time.time()))
        print(f'w={w:g}: started in {d}', flush=True)
    for w, p, log, t0 in procs:
        rc = p.wait()
        log.close()
        print(f'w={w:g}: exit {rc} after {time.time() - t0:.0f}s', flush=True)


if __name__ == '__main__':
    main()
