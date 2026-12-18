"""Shared by the fit scripts: where inputs and outputs live, the loaded log, the
row and flag constants of selection log v3 (docs/architecture/9-selection-log-v3.md).

Inputs and outputs (nothing is written into the repository):
  WORK      every script reads and writes in one work directory: the current
            directory, or $HUGINN_FIT_WORK. v3load.py writes v3.pkl there; the
            others read it and write their .txt / .pkl outputs beside it.
  v2 log    the old Huginn_Selections.jsonl, for the baselines that read the
            old engine's context weights: $HUGINN_FIT_V2, else the
            Huginn_Selections.jsonl beside the v3 file v3load.py read (its
            path is kept in v3.pkl), else none (those baselines then read NaN).
  csv       effects.csv comes from docs/architecture/9-data/.

  synth     HUGINN_FIT_SYNTH: a synth.pkl written by synth.py (rule-labelled
            synthetic decisions from real contexts). load() merges it into the
            log's data when the variable is set, and only then; fitlib trains on
            those decisions with their weights and never evaluates them.
  missed    HUGINN_FIT_MISSED=<weight>: missed-opportunity decisions (missed.py, a prototype)
            built from the log's own nothing records; merged after synth's when the variable
            is set to a weight > 0, and only then. Trained on theta only, never evaluated.

v3.pkl is written by v3load.py from the player's own log; it is not
untrusted input, but do not load a v3.pkl from anywhere else (nor a
synth.pkl: synth.py writes it from the same data).
"""
import datetime as dt
import os
import pickle
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DATA = REPO / 'docs' / 'architecture' / '9-data'
EFFECTS_CSV = DATA / 'effects.csv'
NEEDS_CSV = DATA / 'needs.csv'

F = {'eligible': 1, 'scored': 2, 'held': 4, 'equipped': 8, 'shown': 16, 'wildcard': 32,
     'override': 64, 'remembered': 128, 'addedAtPick': 256, 'favorite': 512}
# A row synth.py inserted into a real context (not a log flag: the game never writes it).
SYN_ROW = 1 << 20
# row tuple indices. FB (the filter that dropped a row that is not eligible, by
# name) and CR (the remaining seconds behind the `covered` cross-feature) start
# at 0.23.46 and are None on older rows (v3load.py). OLD (0.23.53) is None or a
# tuple of the old engine's score parts and the favourites hotkey, indexed by
# O_EST..O_HK: the learner's estimate, confidence alpha, stored evidence n,
# UCB, the recency boost, the prior, the context weight, the floor (a name:
# pass / cold / ctx / util / suppressed, None when not eligible), the utility
# an unscored candidate would have had, the vanilla hotkey 0-7 (v3load.py;
# docs/architecture/9-selection-log-v3.md).
# SHADOW (0.23.56, R8.2) is None or (mu, sd, lm, um, ex): the choice model,
# in shadow at 0.23.56 and the live ranking's score from R8.3 (0.24.0), indexed
# by S_MU..S_EX; lm / um are the D2 feature as the live score read it (0 / 1
# under engine B); ex is (need id, column id) or "learned".
# SHADOW_A (0.24.17) is None or (amu, ar, br, ak, bk): the D2 engine in shadow
# beside the live one, indexed by A_MU..A_BK: engine A's mu, the row's rank
# under A and under the live ranking (1 = first), its key on A's and on the
# live ranking's stateless page (-1 = off); each None when not logged.
FORM, UID, KIND, SRC, CAP, FLAGS, SLOT, UTIL, X, WP, FB, CR, OLD, SHADOW, SHADOW_A = range(15)
O_EST, O_ALPHA, O_N, O_UCB, O_REC, O_PRIOR, O_CW, O_FL, O_WU, O_HK = range(10)
S_MU, S_SD, S_LM, S_UM, S_EX = range(5)
A_MU, A_AR, A_BR, A_AK, A_BK = range(5)


def work_dir():
    d = Path(os.environ.get('HUGINN_FIT_WORK', '.')).resolve()
    try:
        d.relative_to(REPO)
    except ValueError:
        return d
    sys.exit(f'work directory {d} is inside the repository; run from a scratch directory '
             f'(or set HUGINN_FIT_WORK) so no data or output is committed')


def work(name):
    """A file in the work directory."""
    return work_dir() / name


def out_file(name):
    """An output text file in the work directory."""
    return open(work(name), 'w', encoding='utf-8')


def T(s):
    return dt.datetime.strptime(s[:23], '%Y-%m-%d %H:%M:%S.%f')


def load():
    path = work('v3.pkl')
    if not path.exists():
        sys.exit(f'{path} not found: run v3load.py <Huginn_Selections_v3.jsonl> first (same work directory)')
    with open(path, 'rb') as f:
        D = pickle.load(f)
    syn = os.environ.get('HUGINN_FIT_SYNTH')
    if syn:
        import synth             # a sibling script, as the others import common and fitlib
        print(synth.merge_file(D, syn), file=sys.stderr)
    if os.environ.get('HUGINN_FIT_MISSED'):
        import missed            # a sibling script (missed.py): off unless the variable is set
        line = missed.merge_from_env(D)
        if line:
            print(line, file=sys.stderr)
    for d in D['decs']:
        c = D['ctxs'].get(d['ctxkey']) if d['ctxkey'] else None
        d['C'] = c
        d['rows'] = (c['rows'] if c else []) + d['add']
        d['chosen'] = d['rows'][d['row']] if 0 <= d['row'] < len(d['rows']) else None
    return D


def v2_path(D=None):
    """The v2 log for the baselines, or None (see the module docstring)."""
    env = os.environ.get('HUGINN_FIT_V2')
    if env:
        return Path(env)
    if D is None:
        try:
            with open(work('v3.pkl'), 'rb') as f:
                D = pickle.load(f)
        except OSError:
            return None
    src = D.get('source')
    if src:
        p = Path(src).with_name('Huginn_Selections.jsonl')
        if p.exists():
            return p
    return None


def picks(D):
    return [d for d in D['decs'] if d['out'] != 'nothing']
