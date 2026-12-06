"""Join held_v3 with the Oct 7 dump rows + host caps + MGEF classes."""
import csv, sys, json
from collections import defaultdict
W = r'C:\Users\psuba\huginn\analysis\2026-10-10\coverage\work'
DUMP = r'C:\Users\psuba\Documents\My Games\Skyrim.INI\SKSE\Huginn_All.csv'
csv.field_size_limit(10**8)
held = list(csv.DictReader(open(W + r'\held_v3.csv', encoding='utf-8')))
forms = {h['form'] for h in held}
rows = defaultdict(list)
with open(DUMP, encoding='utf-8', errors='replace', newline='') as fh:
    for r in csv.DictReader(fh):
        if r['formID'] in forms: rows[r['formID']].append(r)
mgef = {r['effectFormID']: r for r in csv.DictReader(open(W + r'\mgef.csv', encoding='utf-8'))}
caps = {r['formID']: r for r in csv.DictReader(open(W + r'\caps.csv', encoding='utf-8'))}
def parse(c): return {k: float(v) for k, v in (p.split('=') for p in c.split(';') if p)}
out = []
for h in held:
    rs = rows.get(h['form'], [])
    name = h['name'] or (rs[0]['name'] if rs else '')
    effs = []
    for r in rs:
        if not r['effectFormID']: continue
        m = mgef.get(r['effectFormID'], {})
        effs.append(f"{r['effectName']}[a{r['archetype']} {r['primaryAV']} mag={r['magnitude']} dur={r['duration']} area={r['area']} det={r['detrimental']} hid={m.get('hidden','?')}] -> {m.get('column','?')}{('+'+m['column2']) if m.get('column2') else ''} ({m.get('route','?')})")
    hc = caps.get(h['form'])
    v3 = parse(h['cap']); host = parse(hc['cap']) if hc else {}
    diff = sorted(set(v3) ^ set(host)) if hc else ['(no host cap)']
    out.append(dict(h, name=name, in_dump=bool(rs), plugin=(rs[0]['winningPlugin'] if rs else ''),
                    dump_name=(rs[0]['name'] if rs else ''), playerCount_oct7=(rs[0]['playerCount'] if rs else ''),
                    weaponType=(rs[0]['weaponType'] if rs else ''), keywords=(rs[0]['keywords'][:300] if rs else ''),
                    effects=' | '.join(effs), host_vs_v3_coldiff=';'.join(diff)))
with open(W + r'\held_joined.csv', 'w', newline='', encoding='utf-8') as fh:
    w = csv.DictWriter(fh, fieldnames=list(out[0].keys())); w.writeheader(); w.writerows(out)
print(sum(1 for o in out if o['in_dump']), 'of', len(out), 'in dump')
print(sum(1 for o in out if o['name'] and o['dump_name'] and o['name'] != o['dump_name']), 'name mismatches')
for o in out:
    if o['name'] and o['dump_name'] and o['name'] != o['dump_name']: print('  ', o['form'], o['name'], '!=', o['dump_name'])
