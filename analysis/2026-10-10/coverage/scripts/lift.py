"""Need values at the picks of selected items vs all contexts (LoreRim decisions with a context)."""
import sys, csv
from collections import defaultdict
sys.path.insert(0, r'C:\Users\psuba\huginn\tools\replay')
from replay import iter_v3
LOG = r'C:\Users\psuba\huginn\traces\2026-10-10\selections-v3-after-trace-04.jsonl'
TARGETS = {'FECCC01D':'Staff of Wandering Stars','8D005B76':'Absorb Health','66036A05':'Circle of Strength','0004DEEB':'Fury',
           '6600541E':'Transmutate Stride','0008F3EB':'Muffle','0002B96C':'Ice Spike','0002DD2A':'Sparks','0004DEE2':'Staff of Sparks',
           '8D005B42':'Feather on Self','0005AD5C':'Oakflesh on Self','FE067820':'Flaming Skull','000640B6':'Conjure Spirit Wolf','87270455':'Conjure Skeletal Hero'}
allsum = defaultdict(float); alln = 0
picks = defaultdict(list)
for d in iter_v3([LOG]):
    if d['head']['list'] != 'LoreRim-5' or d['ctx'] is None: continue
    need = d['ctx']['need']
    alln += 1
    for k, v in need.items(): allsum[k] += v
    c = d['chosen']
    if c and c['form'] in TARGETS and d['out'] in ('key', 'wheel', 'menu'):
        picks[c['form']].append(need)
base = {k: v / alln for k, v in allsum.items()}
print('contexts', alln)
rows = []
for f, lst in picks.items():
    means = defaultdict(float)
    for n in lst:
        for k, v in n.items(): means[k] += v / len(lst)
    top = sorted(means.items(), key=lambda kv: -(kv[1] - base.get(kv[0], 0)))[:8]
    print(f"\n{TARGETS[f]} ({len(lst)} picks): " + '; '.join(f"{k} {v:.2f} (base {base.get(k,0):.2f})" for k, v in top))
    for k, v in means.items(): rows.append(dict(item=TARGETS[f], form=f, picks=len(lst), need=k, mean_at_pick=round(v,3), mean_all=round(base.get(k,0),3), lift=round(v-base.get(k,0),3)))
with open(r'C:\Users\psuba\huginn\analysis\2026-10-10\coverage\work\need_lift_at_picks.csv', 'w', newline='', encoding='utf-8') as fh:
    w = csv.DictWriter(fh, fieldnames=list(rows[0].keys())); w.writeheader(); w.writerows(sorted(rows, key=lambda r: (r['item'], -r['lift'])))
