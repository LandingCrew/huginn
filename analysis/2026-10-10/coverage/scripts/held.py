"""Held/picked items from the v3 selection log (LoreRim launches only)."""
import sys, json, csv
from collections import defaultdict, Counter
sys.path.insert(0, r'C:\Users\psuba\huginn\tools\replay')
from replay import iter_v3

LOG = r'C:\Users\psuba\huginn\traces\2026-10-10\selections-v3-after-trace-04.jsonl'
OUT = r'C:\Users\psuba\huginn\analysis\2026-10-10\coverage\work'

items = {}   # form -> dict
chars = Counter(); lists = Counter()
ctx_seen = set()
ndec = 0
for d in iter_v3([LOG]):
    head = d['head']
    lists[head['list']] += 1
    if head['list'] != 'LoreRim-5':
        continue
    chars[d.get('char')] += 1
    ndec += 1
    ctx = d['ctx']
    rows = d['rows']
    key = (head['launch'], id(ctx)) if ctx else None
    count_ctx = ctx is not None and key not in ctx_seen
    if count_ctx: ctx_seen.add(key)
    for r in rows:
        if r['form'] is None: continue
        it = items.setdefault(r['form'], dict(form=r['form'], kind=r['kind'], src=Counter(), held_ctx=0, shown_ctx=0,
                         equipped_ctx=0, picks=Counter(), names=Counter(), cap=None, cap_build=None, caps=set(),
                         first=head['launch'], last=head['launch']))
        it['last'] = head['launch']
        if r['src']: it['src'][r['src']] += 1
        if r['cap'] is not None:
            it['cap'] = r['cap']; it['cap_build'] = head['build']
            it['caps'].add(json.dumps(r['cap'], sort_keys=True))
        if r['kind'] and not it['kind']: it['kind'] = r['kind']
        if count_ctx or r in d['add']:
            if r['flags'] & 4: it['held_ctx'] += 1
            if r['flags'] & 16: it['shown_ctx'] += 1
            if r['flags'] & 8: it['equipped_ctx'] += 1
    c = d['chosen']
    if c is not None and c['form']:
        it = items[c['form']]
        it['picks'][d['out']] += 1
        if d.get('name'): it['names'][d['name']] += 1

print('lists', lists, 'chars', chars, 'decisions', ndec, 'contexts', len(ctx_seen), 'forms', len(items), file=sys.stderr)
out = []
for f, it in items.items():
    out.append(dict(form=f, kind=it['kind'] or '', src=';'.join(sorted(it['src'])), held_ctx=it['held_ctx'],
                    shown_ctx=it['shown_ctx'], equipped_ctx=it['equipped_ctx'],
                    picks=sum(it['picks'].values()), picks_by=';'.join(f'{k}={v}' for k, v in sorted(it['picks'].items())),
                    name=(it['names'].most_common(1)[0][0] if it['names'] else ''),
                    cap_build=it['cap_build'] or '', n_cap_variants=len(it['caps']),
                    first=it['first'], last=it['last'],
                    cap=';'.join(f'{k}={v:.4g}' for k, v in (it['cap'] or {}).items())))
out.sort(key=lambda r: (-r['picks'], -r['held_ctx']))
with open(OUT + r'\held_v3.csv', 'w', newline='', encoding='utf-8') as fh:
    w = csv.DictWriter(fh, fieldnames=list(out[0].keys())); w.writeheader(); w.writerows(out)
print(len(out))
