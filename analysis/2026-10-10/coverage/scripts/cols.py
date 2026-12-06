import csv, sys
from collections import defaultdict, Counter
W = r'C:\Users\psuba\huginn\analysis\2026-10-10\coverage\work'
E = list(csv.DictReader(open(r'C:\Users\psuba\huginn\docs\architecture\9-data\effects.csv', encoding='utf-8')))
lvl = {e['id']: e['level'] for e in E}; fam = {e['id']: e['family'] for e in E}
pairs = {e['id']: [x.strip() for x in e['obvious_needs'].split(';') if x.strip()] for e in E}
H = list(csv.DictReader(open(W + r'\held_joined.csv', encoding='utf-8')))
def parse(c): return {k: float(v) for k, v in (p.split('=') for p in c.split(';') if p)}
mode = sys.argv[1] if len(sys.argv) > 1 else 'items'
for h in H:
    cap = parse(h['cap'])
    effs = {k: v for k, v in cap.items() if lvl.get(k) == 'specific'}
    if mode == 'items':
        if not h['held_ctx'] or int(h['held_ctx']) == 0: continue
        print(f"{h['form']} {h['kind']:7} {h['name'] or h['dump_name']:<45} held={h['held_ctx']:>5} picks={h['picks']:>3} | " + ' '.join(f"{k}={v:.3g}" for k, v in sorted(effs.items(), key=lambda x: -x[1])))
    elif mode == 'effects':
        print(f"## {h['form']} {h['kind']} {h['name'] or h['dump_name']} (held {h['held_ctx']}, picks {h['picks']}) wt={h['weaponType']}")
        for e in h['effects'].split(' | '):
            if e: print('    ', e[:260])
