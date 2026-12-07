"""Missed opportunities, step 1: what the log says about items that sit on a key through a need
episode the player answers with nothing.

usage: HUGINN_FIT_WORK=<work> python measure.py [--dump Huginn_All.csv] [--out measure.txt]
(after tools/fit/v3load.py --char <id> in the same work directory)

Definitions (offline stand-ins for the game's, stated so the numbers can be read):
  episode        a need episode (core/NeedEpisodes.h: onset at v >= 0.5, expiry below 0.25). The
                 log writes one `nothing` record per unanswered stretch (why "end" or, since
                 0.23.51, "lap"); answered episodes write nothing, so they are reconstructed from
                 the contexts: per (launch, gen, need) the need's value is tracked over every
                 context in time order with the same hysteresis, an onset is a context where it
                 crosses 0.5 from off. A pick whose `open` names the need answers the episode
                 open at its press (the latest onset before it). Unanswered = an episode with a
                 `nothing` record of that need (joined by its onset utc).
  answers        an item answers need k when its cap(i) is > 0 on a column that is a positive
                 obvious pair of k (effects.csv). The game's own test (OnsetCounter) is the need
                 term sum_j mu_kj a_j > 0 under the live weights; the obvious pairs are its prior.
  on a key       the row carries the `shown` flag (on the page) and not `equipped` (in use).
  page at onset  the rows of the episode's onset context (the context a lap-0 nothing record
                 joins; for answered episodes the tracked onset context).
  play clock     per launch, the gaps between consecutive records (contexts and decisions),
                 each counted up to 120 s (longer gaps are breaks); launches in order. The game's
                 clock (UpdateHandler, paused menus out) is close to this, not equal.
  b battery      core/Battery.h with the shipped [Learning] values (8 h, 2 h per ln(1+n), 1 h knee,
                 forget below 0.05). An entry is created at the item's first pass-over or pick;
                 a pass-over moves b without renewing the life; a pick renews it. A pass-over is
                 an item on the page (shown, not equipped) at a key / wheel / menu pick of another.
"""
import argparse
import bisect
import csv
import math
import os
import sys
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve()
sys.path.insert(0, str(HERE.parents[3] / 'tools' / 'fit'))
from common import *          # noqa: E402,F401
import fitlib                 # noqa: E402

GAP_CAP = 120.0
LIFE_H, PER_PICK_H, FADE_H, FORGET = 8.0, 2.0, 1.0, 0.05


def retention(idle_h, n):
    L = LIFE_H + PER_PICK_H * math.log1p(max(0.0, n))
    x = (idle_h - L) / FADE_H
    if x > 60:
        return 0.0
    return min(1.0, (1 + math.exp(-L / FADE_H)) / (1 + math.exp(x)))


def names_from_dump(path):
    out = {}
    if not path or not Path(path).exists():
        return out
    csv.field_size_limit(1 << 30)
    with open(path, encoding='utf-8', errors='replace', newline='') as f:
        for r in csv.DictReader(f):
            fid = r.get('formID')
            if fid and fid not in out and r.get('name'):
                out[fid] = r['name']
    return out


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--dump', default=str(Path(os.path.expanduser('~')) / 'Documents/My Games/Skyrim.INI/SKSE/Huginn_All.csv'))
    ap.add_argument('--out', default='measure.txt')
    ap.add_argument('--top', type=int, default=25)
    a = ap.parse_args(argv)
    D = load()
    needs, cols, caps = D['needs'], D['cols'], D['caps']
    obv = fitlib.obvious_pairs(needs, cols)
    pos_cols = defaultdict(set)
    for (k, j), s in obv.items():
        if s > 0:
            pos_cols[k].add(j)
    capd = [dict(c) for c in caps]

    def answers(row, k):
        cid = row[CAP]
        if cid is None or cid < 0:
            return False
        c = capd[cid]
        return any(c.get(j, 0) > 0 for j in pos_cols.get(k, ()))

    def on_key(row):
        fl = row[FLAGS]
        return bool(fl & F['shown']) and not fl & F['equipped']

    names = names_from_dump(a.dump)
    decs = [d for d in D['decs'] if d['list'] != fitlib.SIMONRIM and d['C'] is not None]
    for d in decs:
        if d['out'] != 'nothing' and d.get('form') and d.get('name'):
            names.setdefault(d['form'], d['name'])
    nm = lambda f: names.get(f, f)

    # ---- play clock -------------------------------------------------------------------------
    stamps = defaultdict(list)
    for key, c in D['ctxs'].items():
        if c.get('utc'):
            stamps[key[0]].append(T(c['utc']))
    for d in D['decs']:
        if d.get('utc'):
            stamps[d['launch']].append(T(d['utc']))
    clock = {}
    base = 0.0
    for L in sorted(stamps):
        ts = sorted(stamps[L])
        acc = [0.0]
        for x, y in zip(ts, ts[1:]):
            acc.append(acc[-1] + min(GAP_CAP, (y - x).total_seconds()))
        clock[L] = (ts, [base + v for v in acc])
        base += acc[-1]
    total_play_h = base / 3600

    def play(L, t):
        ts, acc = clock[L]
        i = max(0, bisect.bisect_right(ts, t) - 1)
        return acc[i] + min(GAP_CAP, max(0.0, (t - ts[i]).total_seconds()))

    # ---- episodes from the contexts --------------------------------------------------------
    ctx_by = defaultdict(list)                      # (launch, gen) -> [(t, key, ctx)]
    gen_of_ctx = {}
    for d in D['decs']:
        if d['C'] is not None:
            gen_of_ctx[d['ctxkey']] = d.get('gen', 1)
    for key, c in D['ctxs'].items():
        if not c.get('utc'):
            continue
        g = gen_of_ctx.get(key, 1)
        ctx_by[(key[0], g)].append((T(c['utc']), key, c))
    episodes = {}                                   # eid -> dict
    onset_index = defaultdict(list)                 # (launch, gen, k) -> [(t, eid)]
    for lg, lst in ctx_by.items():
        lst.sort(key=lambda x: (x[0], x[1][1]))
        on = {}
        for t, key, c in lst:
            nv = c['need']
            for k in set(nv) | set(on):
                v = nv.get(k, 0.0)
                if k in on and v < 0.25:
                    del on[k]
                elif k not in on and v >= 0.5:
                    eid = (lg[0], lg[1], k, key[1])
                    on[k] = eid
                    episodes[eid] = {'k': k, 'L': lg[0], 't': t, 'ctx': key, 'picks': [], 'nothing': [], 'secs': 0.0}
                    onset_index[(lg[0], lg[1], k)].append((t, eid))

    def episode_at(L, g, k, t):
        lst = onset_index.get((L, g, k))
        if not lst:
            return None
        i = bisect.bisect_right([x[0] for x in lst], t) - 1
        return lst[i][1] if i >= 0 else None

    picks = [d for d in decs if d['out'] != 'nothing' and d['chosen'] is not None]
    nothings = [d for d in decs if d['out'] == 'nothing' and d.get('ep')]
    unjoined_picks = 0
    for d in picks:
        tp = T(d['utc']) - fitlib.dt.timedelta(milliseconds=d.get('confirmMs') or 0)
        for k in d.get('open') or []:
            e = episode_at(d['launch'], d.get('gen', 1), k, tp)
            if e is None:
                unjoined_picks += 1
                continue
            episodes[e]['picks'].append(d)
    unjoined_nothing = 0
    for d in nothings:
        k = d['ep']['gi']
        onset = T(d['ep']['onset'])
        e = episode_at(d['launch'], d.get('gen', 1), k, onset + fitlib.dt.timedelta(milliseconds=500))
        if e is None:
            # an onset the contexts did not show: its own episode, keyed by the onset utc
            e = (d['launch'], d.get('gen', 1), k, 'n:' + d['ep']['onset'])
            if e not in episodes:
                ck = d['ctxkey'] if d['ep'].get('lap', 0) == 0 else None
                episodes[e] = {'k': k, 'L': d['launch'], 't': onset, 'ctx': ck, 'picks': [], 'nothing': [], 'secs': 0.0}
            unjoined_nothing += 1
        episodes[e]['nothing'].append(d)
        episodes[e]['secs'] += float(d['ep'].get('durSec') or 0.0)

    # an episode with a nothing record of its need is unanswered (its last stretch at least);
    # one with picks and no nothing record answered; one with neither is open at a load / death
    # or its record was dropped: left out.
    per_need = defaultdict(Counter)
    item_need = defaultdict(Counter)                # (form, k) -> counts
    item_secs = defaultdict(float)
    unans_page = Counter()                          # unanswered episodes by what the page held
    unans_items = Counter()                         # how many answering items the page held
    for eid, e in episodes.items():
        k = e['k']
        if not e['picks'] and not e['nothing']:
            continue
        ctx = D['ctxs'].get(e['ctx']) if e['ctx'] else None
        if ctx is None and e['nothing']:
            ctx = e['nothing'][0]['C']
        page = [r for r in (ctx['rows'] if ctx else []) if on_key(r)]
        ans = {r[FORM] for r in page if answers(r, k)}
        unanswered = bool(e['nothing']) and not e['picks']
        partly = bool(e['nothing']) and bool(e['picks'])
        per_need[k]['episodes'] += 1
        per_need[k]['unanswered'] += unanswered
        per_need[k]['partly (lapped, a later stretch answered)'] += partly
        per_need[k]['answered'] += (not e['nothing'])
        per_need[k]['with an answer on the page'] += bool(ans)
        per_need[k]['unanswered with an answer on the page'] += unanswered and bool(ans)
        per_need[k]['secs unanswered'] += e['secs']
        if unanswered:
            unans_items[min(len(ans), 4)] += 1
            unans_page['an answer on the page' if ans else 'no answer on the page'] += 1
        chosen_forms = {d['chosen'][FORM] for d in e['picks']}
        for f in ans:
            c = item_need[(f, k)]
            c['opportunities'] += 1
            if f in chosen_forms:
                c['used it'] += 1
            elif e['picks']:
                c['used something else'] += 1
            else:
                c['used nothing'] += 1
                item_secs[(f, k)] += e['secs']

    # ---- b battery: what the fade erases ----------------------------------------------------
    events = defaultdict(list)                      # form -> [(play s, 'pass'|'pick')]
    for d in picks:
        t = T(d['utc']) - fitlib.dt.timedelta(milliseconds=d.get('confirmMs') or 0)
        s = play(d['launch'], t)
        events[d['chosen'][FORM]].append((s, 'pick'))
        for r in d['C']['rows']:
            if on_key(r) and r[FORM] != d['chosen'][FORM]:
                events[r[FORM]].append((s, 'pass'))
    end_s = base
    fade = Counter()
    per_item_fade = []
    for f, ev in events.items():
        ev.sort()
        created = None; n = 0.0; passes = 0; chosen_at = None
        erased = kept = 0; forgets = 0; picks_f = 0
        for s, kind in ev:
            if created is not None:
                r = retention((s - chosen_at) / 3600, n)
                if r < FORGET:
                    erased += passes; forgets += 1
                    created = None; n = 0.0; passes = 0
            if created is None:
                created = chosen_at = s
            if kind == 'pick':
                r = retention((s - chosen_at) / 3600, n)
                n = n * r + 1; chosen_at = s; picks_f += 1
                kept += passes; passes = 0           # renewed: the passes so far live on in mu
            else:
                passes += 1
        if created is not None:
            r = retention((end_s - chosen_at) / 3600, n)
            if r < FORGET:
                erased += passes; forgets += 1
            else:
                kept += passes
        fade['passes'] += erased + kept
        fade['passes erased by the fade'] += erased
        fade['forget events'] += forgets
        if picks_f == 0:
            fade['never-picked items passed over'] += 1
            fade['passes of never-picked items'] += erased + kept
            fade['  of them erased'] += erased
        per_item_fade.append((erased, erased + kept, forgets, picks_f, f))

    # ---- report -----------------------------------------------------------------------------
    out = open(work(a.out), 'w', encoding='utf-8')

    def P(*x):
        print(*x)
        print(*x, file=out)

    P(f'character {D.get("char")}; {len(decs)} decisions ({len(picks)} picks, {len(nothings)} nothing records); '
      f'{len(clock)} launches; play clock {total_play_h:.1f} h (gaps capped at {GAP_CAP:.0f} s)')
    P(f'episodes reconstructed: {len(episodes)}; picks not joined to an episode of an open need: {unjoined_picks}; '
      f'nothing records whose onset no context showed: {unjoined_nothing}')
    tot = Counter()
    for c in per_need.values():
        tot.update(c)
    P(f'\n== all needs: {tot["episodes"]} judged episodes; answered {tot["answered"]}, unanswered {tot["unanswered"]} '
      f'({tot["unanswered"] / max(1, tot["episodes"]):.0%}), partly {tot["partly (lapped, a later stretch answered)"]}')
    P(f'   unanswered with an answering item on a key at the onset: {tot["unanswered with an answer on the page"]} '
      f'({tot["unanswered with an answer on the page"] / max(1, tot["unanswered"]):.0%} of unanswered); '
      f'unanswered seconds {tot["secs unanswered"] / 3600:.1f} h of stretches (needs overlap)')
    P(f'   answering items on the page in an unanswered episode (0,1,2,3,4+): '
      + ', '.join(str(unans_items[i]) for i in range(5)))
    P('\n== per need (episodes judged >= 20), sorted by unanswered with an answer on the page')
    P(f'  {"need":28} {"episodes":>8} {"answered":>8} {"unans":>6} {"unans%":>6} {"ans on pg":>9} {"unans+ans on pg":>15} {"unans h":>7}')
    for k, c in sorted(per_need.items(), key=lambda kv: -kv[1]['unanswered with an answer on the page']):
        if c['episodes'] < 20:
            continue
        P(f'  {needs[k][:28]:28} {c["episodes"]:8} {c["answered"]:8} {c["unanswered"]:6} '
          f'{c["unanswered"] / c["episodes"]:6.0%} {c["with an answer on the page"]:9} '
          f'{c["unanswered with an answer on the page"]:15} {c["secs unanswered"] / 3600:7.1f}')
    P(f'\n== items x need: on a key at the onset of an episode of a need they answer (top {a.top} by "used nothing")')
    P(f'  {"item":34} {"need":24} {"opps":>5} {"used it":>7} {"other":>6} {"nothing":>7} {"use%":>5} {"unused h":>8}')
    rows = sorted(item_need.items(), key=lambda kv: -kv[1]['used nothing'])
    for (f, k), c in rows[:a.top]:
        P(f'  {nm(f)[:34]:34} {needs[k][:24]:24} {c["opportunities"]:5} {c["used it"]:7} {c["used something else"]:6} '
          f'{c["used nothing"]:7} {c["used it"] / max(1, c["opportunities"]):5.0%} {item_secs[(f, k)] / 3600:8.2f}')
    big = [(fk, c) for fk, c in item_need.items() if c['opportunities'] >= 20]
    never = [(fk, c) for fk, c in big if c['used it'] == 0]
    P(f'\n  item x need pairs with >= 20 opportunities: {len(big)}; never used in them: {len(never)}; '
      f'used in < 5% of them: {sum(1 for _, c in big if c["used it"] < 0.05 * c["opportunities"])}')
    allc = Counter()
    for c in item_need.values():
        allc.update(c)
    P(f'  all item x need opportunities: {allc["opportunities"]}; used it {allc["used it"]} '
      f'({allc["used it"] / max(1, allc["opportunities"]):.1%}), used something else {allc["used something else"]}, '
      f'used nothing {allc["used nothing"]} ({allc["used nothing"] / max(1, allc["opportunities"]):.0%})')
    P('\n== the b battery (core/Battery.h at the shipped values) on this play clock')
    P(f'  shown pass-overs at picks: {fade["passes"]}; erased by a forget before the log ends: '
      f'{fade["passes erased by the fade"]} ({fade["passes erased by the fade"] / max(1, fade["passes"]):.0%}); forget events {fade["forget events"]}')
    P(f'  never-picked items passed over: {fade["never-picked items passed over"]}, their pass-overs '
      f'{fade["passes of never-picked items"]}, erased {fade["  of them erased"]} '
      f'({fade["  of them erased"] / max(1, fade["passes of never-picked items"]):.0%})')
    P(f'  top {a.top} items by pass-overs erased (erased / passes, forgets, picks):')
    for er, ps, fo, pk, f in sorted(per_item_fade, reverse=True)[:a.top]:
        P(f'    {nm(f)[:40]:40} {er:5} / {ps:5}  forgets {fo:3}  picks {pk:4}')
    out.close()


if __name__ == '__main__':
    main()
