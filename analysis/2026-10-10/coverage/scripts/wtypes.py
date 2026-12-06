import csv, re
from collections import Counter
csv.field_size_limit(10**8)
seen=set(); c=Counter(); ex={}
with open(r'C:\Users\psuba\Documents\My Games\Skyrim.INI\SKSE\Huginn_All.csv', encoding='utf-8', errors='replace', newline='') as fh:
    for r in csv.DictReader(fh):
        if r['kind']!='Weapon' or r['formID'] in seen: continue
        seen.add(r['formID'])
        if r['playable']!='1': continue
        kws=r['keywords'].split(';')
        types=sorted({k for k in kws if re.match(r'^(WeapType|OCF_WeapType)',k)})
        key=(r['weaponType'], tuple(t for t in types if t not in ('WeapTypeWarhammer',)) )
        for t in types: c[(r['weaponType'],t)]+=1
        ex.setdefault((r['weaponType'],tuple(types)), r['name'])
for (wt,t),n in sorted(c.items(), key=lambda x:(x[0][0],-x[1])): print(wt,t,n)
