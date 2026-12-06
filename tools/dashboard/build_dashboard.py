"""Huginn under the hood: one self-contained HTML page from the selection log.

Reads selection log v3 (docs/architecture/9-selection-log-v3.md) through
tools/replay/replay.py's iter_v3, the bootstrap's theta, and Huginn_All.csv for
item names, and writes one file with no outside dependency:

  Fig. 1  one logged decision, stepped through the pipeline: the need vector,
          what the player held, what the filters dropped, the ranking on mu,
          the memoryless page, the live page, what the player chose.
  Fig. 2  the matrix behind the score: theta, n * theta and n * theta * cap(i)
          for that decision, as an isometric bar field.

What the page can and cannot say:
- Only what the log recorded. A context is taken at a press, a menu, an onset or
  a lap, not every tick, so this is a replay of decisions, not a live view.
- The stage track is in counts, not milliseconds: per-stage timing exists only in
  Tracy captures (the logs carry a tick average and peak).
- Fig. 2 reads the BOOTSTRAP's theta. The log has each row's mu, not the live
  weights, so the page shows the gap between the two rather than hiding it.
- The memoryless page is `bk` (core/SlotAllocStateless.h). `pipe` and the eligible
  rows can come from different runs, so the two pages can differ for that reason
  as well as through the slot hold.

Names: a pick's own logged name first, then Huginn_All.csv by FormID. A dynamic FF
form means something only within its launch and load (dec.gen), so it is its own
entry per load, named only by a pick of that load: Huginn_All.csv cannot name one.

usage:  python -I tools/dashboard/build_dashboard.py [<v3 file> ...]
            [--char ID] [--nothing-every N] [--out PATH]
            [--bootstrap PATH] [--names PATH]

With no file: the live log and the newest rolled segment. With no --char: the
character of the newest decision. Every `nothing` is a mark on the session strip;
every Nth also keeps its context, so the page stays a few MB.

The output holds your log data, so it goes to build/ (ignored by git).
"""
import argparse
import csv
import importlib.util
import json
import os
import sys
from datetime import datetime, timezone
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
sys.dont_write_bytecode = True

SKSE_DIR = Path(os.path.expanduser('~/Documents/My Games/Skyrim.INI/SKSE'))
TEMPLATE = HERE / 'dashboard.template.html'
PLACEHOLDER = '/*__HUGINN_DATA__*/null'

# The kinds the tiles show: eight at most, in the palette's fixed order.
KIND_GROUPS = ['Spell', 'Potion', 'Scroll', 'Food', 'Poison', 'Weapon', 'Armor', 'Other']
KIND_FOLD = {'Ammo': 'Weapon', 'SoulGem': 'Other', 'Light': 'Other'}
OUTCOMES = ['key', 'wheel', 'menu', 'nothing']
MIN_NEED = 0.001   # a logged need below this draws nothing and scores nothing


def _load_by_path(name, path):
    # python -I leaves the script's folder off sys.path.
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


replay = _load_by_path('replay', HERE.parent / 'replay' / 'replay.py')
# The old engine's shadow tally (tools/shadow/ retired in 0.24.57; old v3 logs still carry it).
shadow = _load_by_path('shadow_tally', HERE / 'shadow_tally.py')


def num(v):
    """4 significant digits, as the log writes them. None stays None."""
    return None if v is None else float(f'{v:.4g}')


def epoch_ms(utc):
    t = datetime.strptime(utc, '%Y-%m-%d %H:%M:%S.%f').replace(tzinfo=timezone.utc)
    return int(t.timestamp() * 1000)


def form_key(form, scope):
    """The forms table's key: a dynamic FF form is a different form in each load."""
    return (form, scope if form.upper().startswith('FF') else None)


def kind_group(kind):
    """A row's kind as a tile group: None (not in the catalog) reads Other."""
    if kind is None:
        return KIND_GROUPS.index('Other')
    kind = KIND_FOLD.get(kind, kind)
    return KIND_GROUPS.index(kind) if kind in KIND_GROUPS else KIND_GROUPS.index('Other')


class Table:
    """Strings or tuples to small ints, in first-seen order."""

    def __init__(self, items=()):
        self.items, self.index = [], {}
        for item in items:
            self.id(item)

    def id(self, item):
        if item not in self.index:
            self.index[item] = len(self.items)
            self.items.append(item)
        return self.index[item]


class Collector:
    """One character's decisions, compacted for the page."""

    def __init__(self, tables, nothing_every):
        self.t = tables
        self.every = max(1, nothing_every)
        self.nothing_seen = 0
        self.marks = []       # one per decision: [ms, outcome, detail or -1, reach, launch, label]
        self.details = []     # the decisions the page can open
        self.ctxs = []
        self.ctx_index = {}   # (launch, ctx id) -> index; ctx ids are unique within a launch
        self.launches = Table()
        self.launch_info = {}
        self.reach = shadow.Cell()
        self.keyed = shadow.Cell()
        self.reach_no_shadow = 0
        self.key_no_shadow = 0
        self.outcomes = dict.fromkeys(OUTCOMES, 0)
        self.newest = 0

    def row(self, r, scope):
        t = self.t
        ex = r.get('ex')
        ex_need, ex_col = (t.needs.id(ex[0]), t.cols.id(ex[1])) if isinstance(ex, tuple) else (-1, -1)
        cap = -1
        if r.get('cap'):
            cap = t.caps.id(tuple(sorted((t.cols.id(c), num(v)) for c, v in r['cap'].items())))
        # A cross-feature fills the effect column of its name (covered has none).
        x = [[t.cols.index[c], num(v)] for c, v in r.get('x', {}).items() if c in t.cols.index]
        return [t.forms.id(form_key(r['form'], scope)), kind_group(r.get('kind')), r['flags'], r['slot'],
                -1 if r.get('fb') is None else t.filters.id(r['fb']),
                num(r.get('mu')), num(r.get('sd')), ex_need, ex_col,
                r.get('br'), r.get('ar'), r.get('ak'), r.get('bk'), cap, x or 0]

    def ctx(self, d):
        c = d['ctx']
        scope = (d.get('launch'), d.get('gen'))
        key = (d.get('launch'), c.get('id'))
        if key in self.ctx_index:
            return self.ctx_index[key]
        t = self.t
        pipe = c.get('pipe') or {}
        old = c.get('old') or {}
        needs = sorted(((t.needs.id(k), num(v)) for k, v in c['need'].items() if v >= MIN_NEED),
                       key=lambda p: -p[1])
        self.ctxs.append({
            'utc': c.get('utc'), 'why': c.get('why'), 'menu': c.get('menu'), 'race': c.get('race'),
            'env': c.get('env'), 'page': pipe.get('page'), 'slots': pipe.get('slots'),
            'ageMs': pipe.get('ageMs'), 'scored': old.get('scored'), 'total': old.get('total'),
            'needs': needs, 'rows': [self.row(r, scope) for r in c['rows']],
        })
        self.ctx_index[key] = len(self.ctxs) - 1
        return self.ctx_index[key]

    def add(self, d):
        out = d.get('out')
        ms = epoch_ms(d['utc'])
        self.newest = max(self.newest, ms)
        self.outcomes[out] = self.outcomes.get(out, 0) + 1
        launch = d.get('launch') or '?'
        head = d.get('head') or {}
        self.launch_info.setdefault(launch, {'build': head.get('build'), 'list': head.get('list')})

        cls = shadow.pick_class(d)
        if cls is not None:
            ran = shadow.shadow_ran(d)
            if cls == 'reach':
                self.reach.add(d['chosen']) if ran else None
                self.reach_no_shadow += not ran
            else:
                self.keyed.add(d['chosen']) if ran else None
                self.key_no_shadow += not ran

        scope = (d.get('launch'), d.get('gen'))
        if d.get('form') and d.get('name') and d.get('chosen') is not None:
            self.t.names.setdefault(form_key(d['form'], scope), d['name'])

        keep = out != 'nothing'
        ep = d.get('ep') or {}
        if out == 'nothing':
            keep = self.nothing_seen % self.every == 0
            self.nothing_seen += 1
        detail = -1
        if keep and d.get('ctx') is not None:
            self.details.append({
                'ctx': self.ctx(d), 'out': out, 'name': d.get('name'), 'via': d.get('via'),
                'how': d.get('how'), 'utc': d['utc'], 'row': d.get('row', -1),
                'add': [self.row(r, scope) for r in d.get('add', [])], 'confirmMs': d.get('confirmMs'),
                'reach': cls == 'reach', 'launch': self.launches.id(launch),
                'ep': {'need': ep.get('need'), 'durSec': num(ep.get('durSec')), 'peak': num(ep.get('peak'))} if ep else None,
            })
            detail = len(self.details) - 1
        label = d.get('name') if out != 'nothing' else ep.get('need')
        self.marks.append([ms, OUTCOMES.index(out) if out in OUTCOMES else 3, detail,
                           1 if cls == 'reach' else 0, self.launches.id(launch), label])


class Tables:
    def __init__(self, needs=(), cols=()):
        self.needs = Table(needs)
        self.cols = Table(cols)
        self.forms = Table()
        self.filters = Table()
        self.caps = Table()
        self.names = {}   # form_key -> a pick's logged name


def read_bootstrap(path):
    """theta as the page reads it, or None without a usable file."""
    try:
        b = json.loads(Path(path).read_text(encoding='utf-8'))
        return {'needs': b['needs'], 'cols': b['cols'], 'theta': [[num(v) for v in row] for row in b['theta']],
                'created': b.get('created_utc'), 'spec': (b.get('model') or {}).get('spec')}
    except (OSError, ValueError, KeyError, TypeError) as err:
        print(f'no bootstrap ({err}): Fig. 2 is left out', file=sys.stderr)
        return None


def read_names(path, forms):
    """FormID -> name from Huginn_All.csv, for the forms the page uses. Never an FF
    form: those are dynamic, and the file's load is not the log's."""
    names = {}
    wanted = {f for f in forms if not f.upper().startswith('FF')}
    csv.field_size_limit(1 << 30)
    try:
        with open(path, encoding='utf-8', errors='replace', newline='') as f:
            for row in csv.DictReader(f):
                form = row.get('formID')
                if form in wanted and row.get('name') and form not in names:
                    names[form] = row['name']
    except OSError as err:
        print(f'no names ({err}): tiles show FormIDs', file=sys.stderr)
    return names


def default_logs():
    live = SKSE_DIR / 'Huginn_Selections_v3.jsonl'
    rolled = sorted(SKSE_DIR.glob('Huginn_Selections_v3-*.jsonl'), key=lambda p: p.stat().st_mtime)
    return ([rolled[-1]] if rolled else []) + ([live] if live.exists() else [])


def collect(paths, tables, nothing_every, char=None):
    """{character: Collector}; damage is counted, as iter_v3 does."""
    by_char, stats = {}, {}
    for d in replay.iter_v3([str(p) for p in paths], stats):
        who = d.get('char') or '?'
        if char and who != char:
            continue
        if who not in by_char:
            by_char[who] = Collector(tables, nothing_every)
        by_char[who].add(d)
    return by_char, stats


def page_data(c, tables, boot, names, paths, stats, who):
    """The JSON the template reads."""
    order = sorted(range(len(c.marks)), key=lambda i: c.marks[i][0])
    forms = [{'f': key[0], 'n': tables.names.get(key) or names.get(key[0])} for key in tables.forms.items]
    return {
        'built': datetime.now(timezone.utc).strftime('%Y-%m-%d %H:%M UTC'),
        'char': who,
        'files': [Path(p).name for p in paths],
        'damage': {k: v for k, v in stats.items() if v},
        'kinds': KIND_GROUPS,
        'outcomes': OUTCOMES,
        'counts': c.outcomes,
        'needs': tables.needs.items,
        'cols': tables.cols.items,
        'filters': tables.filters.items,
        'forms': forms,
        'caps': [list(map(list, cap)) for cap in tables.caps.items],
        'launches': [{'id': k, **c.launch_info.get(k, {})} for k in c.launches.items],
        'marks': [c.marks[i] for i in order],
        'details': c.details,
        'ctxs': c.ctxs,
        'shadow': {'reach': c.reach.as_dict(), 'key': c.keyed.as_dict(),
                   'reachNoShadow': c.reach_no_shadow, 'keyNoShadow': c.key_no_shadow},
        'boot': boot,
    }


def render(data, template=TEMPLATE):
    html = Path(template).read_text(encoding='utf-8')
    if PLACEHOLDER not in html:
        raise ValueError(f'{template}: no data placeholder')
    # Item names come from plugins: nothing in them may close the script element.
    text = json.dumps(data, separators=(',', ':'), allow_nan=False).replace('</', '<\\/')
    return html.replace(PLACEHOLDER, text)


def build(paths, out, bootstrap, names_csv, nothing_every, char=None):
    boot = read_bootstrap(bootstrap)
    tables = Tables(boot['needs'] if boot else (), boot['cols'] if boot else ())
    by_char, stats = collect(paths, tables, nothing_every, char)
    if not by_char:
        raise SystemExit('no decisions in the given logs')
    who, c = max(by_char.items(), key=lambda kv: kv[1].newest)
    names = read_names(names_csv, [key[0] for key in tables.forms.items])
    data = page_data(c, tables, boot, names, paths, stats, who)
    html = render(data)
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(html, encoding='utf-8')
    named = sum(1 for f in data['forms'] if f['n'])
    print(f"{out}: {len(html) / 1e6:.1f} MB, character {who}")
    print(f"  {len(c.marks)} decisions ({c.outcomes}), {len(c.details)} openable, {len(c.ctxs)} contexts")
    print(f"  {named} of {len(data['forms'])} forms named; damage {data['damage'] or 'none'}")
    if len(by_char) > 1:
        print(f"  other characters left out: {sorted(k for k in by_char if k != who)} (--char ID)")
    return data


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('files', nargs='*', help='v3 logs, oldest first (default: live log + newest rolled segment)')
    ap.add_argument('--char', help="one character's decisions (default: the newest decision's)")
    ap.add_argument('--nothing-every', type=int, default=25, help='keep every Nth nothing context (default 25)')
    ap.add_argument('--bootstrap', default=REPO / 'configs' / 'Huginn_Bootstrap.json')
    ap.add_argument('--names', default=SKSE_DIR / 'Huginn_All.csv')
    ap.add_argument('--out', default=REPO / 'build' / 'dashboard' / 'huginn-dashboard.html')
    args = ap.parse_args()
    paths = args.files or default_logs()
    if not paths:
        raise SystemExit(f'no selection logs in {SKSE_DIR}')
    build(paths, args.out, args.bootstrap, args.names, args.nothing_every, args.char)


if __name__ == '__main__':
    main()
