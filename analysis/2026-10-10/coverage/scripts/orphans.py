import csv
from collections import defaultdict
W = r'C:\Users\psuba\huginn\analysis\2026-10-10\coverage\work'
E = list(csv.DictReader(open(r'C:\Users\psuba\huginn\docs\architecture\9-data\effects.csv', encoding='utf-8')))
N = list(csv.DictReader(open(r'C:\Users\psuba\huginn\docs\architecture\9-data\needs.csv', encoding='utf-8')))
lvl = {e['id']: e['level'] for e in E}; fam = {e['id']: e['family'] for e in E}
pairs = {e['id']: [x.strip() for x in e['obvious_needs'].split(';') if x.strip()] for e in E}
H = [h for h in csv.DictReader(open(W + r'\held_joined.csv', encoding='utf-8')) if int(h['held_ctx'] or 0) > 0 or int(h['picks'] or 0) > 0]
def parse(c): return {k: float(v) for k, v in (p.split('=') for p in c.split(';') if p)}
col_items = defaultdict(list)
item_rows = []
for h in H:
    cap = parse(h['cap'])
    effs = [k for k in cap if lvl.get(k) == 'specific']
    allcols = list(cap)
    for k in allcols: col_items[k].append(h)
    own = {k: pairs.get(k, []) for k in effs}
    fampairs = {k: pairs.get(fam.get(k, ''), []) for k in effs}
    orphan = [k for k in effs if not own[k] and not fampairs[k]]
    famonly = [k for k in effs if not own[k] and fampairs[k]]
    # needs reachable through any column of the item (effect + modifier + stats)
    reach = sorted({n for k in allcols for n in pairs.get(k, [])} | {n for k in effs for n in pairs.get(fam.get(k,''), [])})
    item_rows.append(dict(form=h['form'], kind=h['kind'], name=h['name'] or h['dump_name'], held_ctx=h['held_ctx'], picks=h['picks'],
                          effect_cols=';'.join(effs), orphan_cols=';'.join(orphan), family_only_cols=';'.join(famonly),
                          n_needs_reachable=len(reach), needs_reachable=';'.join(reach)))
with open(W + r'\held_pairs.csv', 'w', newline='', encoding='utf-8') as fh:
    w = csv.DictWriter(fh, fieldnames=list(item_rows[0].keys())); w.writeheader(); w.writerows(item_rows)
# column-level summary
print('== effect columns held: col | own pairs | family pairs | n items | held ctx sum | picks sum | items')
rows = []
for k, hs in col_items.items():
    if lvl.get(k) not in ('specific', 'family'): continue
    rows.append((k, len(pairs.get(k, [])), len(pairs.get(fam.get(k, ''), [])) if lvl.get(k)=='specific' else '-', len(hs), sum(int(h['held_ctx']) for h in hs), sum(int(h['picks']) for h in hs), ', '.join((h['name'] or h['dump_name']) for h in sorted(hs, key=lambda h: -int(h['picks']))[:5])))
for r in sorted(rows, key=lambda r: (r[1] > 0, -r[5])): print(' | '.join(map(str, r)))
# dead needs
held_cols = {k for k in col_items}
print('\n== needs: id | status | priority | paired cols | paired cols held')
need_cols = defaultdict(list)
for e in E:
    for n in pairs[e['id']]: need_cols[n].append(e['id'])
for n in N:
    pc = need_cols.get(n['id'], [])
    hc = [c for c in pc if c in held_cols]
    # family pair reaches via any specific held in the family
    hc2 = [c for c in pc if lvl.get(c)=='family' and any(fam.get(k)==c for k in held_cols)]
    print(n['id'], '|', n['status'], '|', n['priority'], '|', ';'.join(pc), '|', ';'.join(sorted(set(hc+hc2))))
