import csv, re
from collections import defaultdict
csv.field_size_limit(10**8)
W = r'C:\Users\psuba\huginn\analysis\2026-10-10\coverage\work'
E = list(csv.DictReader(open(r'C:\Users\psuba\huginn\docs\architecture\9-data\effects.csv', encoding='utf-8')))
lvl = {e['id']: e['level'] for e in E}; fam = {e['id']: e['family'] for e in E}
pairs = {e['id']: [x for x in e['obvious_needs'].split('; ') if x] for e in E}
caps = {r['formID']: r for r in csv.DictReader(open(W + r'\caps.csv', encoding='utf-8'))}
held = {r['form'] for r in csv.DictReader(open(W + r'\held_joined.csv', encoding='utf-8'))}
spells = {}
with open(r'C:\Users\psuba\Documents\My Games\Skyrim.INI\SKSE\Huginn_All.csv', encoding='utf-8', errors='replace', newline='') as fh:
    for r in csv.DictReader(fh):
        if r['kind'] != 'Spell' or r['taughtByTome'] != '1': continue
        s = spells.setdefault(r['formID'], dict(form=r['formID'], name=r['name'], plugin=r['winningPlugin'], cost=r['magickaCost'], casting=r['castingType'], ekw=set(), effs=[]))
        s['ekw'].update(k for k in r['effectKeywords'].split(';') if k)
        if r['effectName']: s['effs'].append(r['effectName'])
def school(s):
    for k in s['ekw']:
        m = re.match(r'WB_(Alteration|Conjuration|Destruction|Illusion|Restoration)', k)
        if m: return m.group(1)
    return ''
out = []
for f, s in spells.items():
    c = caps.get(f)
    cap = dict(p.split('=') for p in c['cap'].split(';') if p) if c else {}
    effs = [k for k in cap if lvl.get(k) == 'specific']
    unp = [k for k in effs if not pairs.get(k) and not pairs.get(fam.get(k, ''))]
    sch = school(s)
    out.append(dict(form=f, name=s['name'], school_kw=sch, cost=s['cost'], casting=s['casting'], plugin=s['plugin'], held=f in held,
                    in_scope=bool(c), effect_cols=';'.join(f"{k}={float(cap[k]):.3g}" for k in effs), unpaired=';'.join(unp)))
out.sort(key=lambda r: (r['school_kw'], float(r['cost'] or 0)))
with open(W + r'\tome_spells.csv', 'w', newline='', encoding='utf-8') as fh:
    w = csv.DictWriter(fh, fieldnames=list(out[0].keys())); w.writeheader(); w.writerows(out)
from collections import Counter
print(len(out), Counter(r['school_kw'] for r in out))
for r in out:
    if r['school_kw'] in ('Conjuration', 'Destruction', 'Alteration') and float(r['cost'] or 0) <= 400:
        print(r['school_kw'][:4], r['cost'], r['casting'], ('H ' if r['held'] else '  ') + r['name'], '|', r['effect_cols'][:120], '| UNPAIRED:' + r['unpaired'] if r['unpaired'] else '')
