"""Approximate the load-order populations of a few graded columns from the dump,
to show where a held spell would rank if its strength counted a channel/duration.
Approximation: raw per item = max over its visible+hidden rows mapped to the column
(Amount: mag*max(dur,1); Level: constant? mag : mag*min(dur,3600)/3600). Wrapper payloads ignored."""
import csv, bisect
from collections import defaultdict
csv.field_size_limit(10**8)
W = r'C:\Users\psuba\huginn\analysis\2026-10-10\coverage\work'
mgef = {r['effectFormID']: r for r in csv.DictReader(open(W + r'\mgef.csv', encoding='utf-8'))}
inscope = {r['formID'] for r in csv.DictReader(open(W + r'\caps.csv', encoding='utf-8'))}
COLS = {'absorb_health':'A','absorb_stamina':'A','damage_health_shock':'A','restore_health':'A','damage_health_frost':'A',
        'utility_carry_weight':'L','defense_armor':'L','fortify_skill_destruction':'L','fortify_skill_conjuration':'L','resist_frost':'L','fortify_vital_magicka':'L','movement_speed':'L','fortify_skill_speech':'L'}
raw = defaultdict(dict); kinds = defaultdict(dict); casting = {}
with open(r'C:\Users\psuba\Documents\My Games\Skyrim.INI\SKSE\Huginn_All.csv', encoding='utf-8', errors='replace', newline='') as fh:
    for r in csv.DictReader(fh):
        if r['formID'] not in inscope or not r['effectFormID']: continue
        m = mgef.get(r['effectFormID']);
        if not m: continue
        for c in (m['column'], m['column2']):
            if c not in COLS: continue
            try: mag = abs(float(r['magnitude'] or 0)); dur = float(r['duration'] or 0)
            except ValueError: continue
            if COLS[c] == 'A': v = mag * max(min(dur, 3600), 1)
            else:
                const = r['castingType'] == '0' or r['kind'] in ('Armor',) or (r['kind']=='Weapon')
                v = mag if (const or dur == 0) else mag * min(dur, 3600) / 3600
            if v <= 0: continue
            raw[c][r['formID']] = max(raw[c].get(r['formID'], 0), v)
            kinds[c][r['formID']] = r['kind']
def pct(pop, x): return max(bisect.bisect_right(pop, x), 1) / len(pop)
for c, d in raw.items():
    pop = sorted(d.values())
    from collections import Counter
    kc = Counter(kinds[c].values())
    print(f"{c}: N={len(pop)} kinds={dict(kc)} median={pop[len(pop)//2]:.3g} p10={pop[len(pop)//10]:.3g} p90={pop[9*len(pop)//10]:.3g}")
    probes = {'absorb_health':[8,24,40,80],'absorb_stamina':[4,20,60,120],'damage_health_shock':[16,48,80],'restore_health':[16,48,80,100],
              'utility_carry_weight':[8*60/3600,8,15*900/3600],'defense_armor':[100*60/3600,100*0.5, 100],'fortify_skill_destruction':[10*120/3600,10,4],
              'resist_frost':[50*120/3600,50,10],'movement_speed':[10,6*120/3600],'fortify_skill_speech':[15*60/3600,15],'damage_health_frost':[30],
              'fortify_skill_conjuration':[15*120/3600,15],'fortify_vital_magicka':[80*300/3600,80,20*1800/3600]}.get(c, [])
    print('   ', '; '.join(f"x={x:.3g} -> {pct(pop,x):.3f}" for x in probes))
