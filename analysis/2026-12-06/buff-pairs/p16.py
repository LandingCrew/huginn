import csv, collections
P = 'C:/Users/psuba/Documents/My Games/Skyrim.INI/SKSE/Huginn_All.csv'
HAND = {'fortify_skill_' + s for s in ['destruction', 'conjuration', 'restoration', 'alteration', 'illusion', 'archery', 'one_handed', 'two_handed', 'block']}
forms = collections.defaultdict(set)
kind = {}
name = {}
with open(P, encoding='utf8', errors='replace', newline='') as f:
    for d in csv.DictReader(f):
        if d['effectKept'] != '1':
            continue
        k = d['plugin'] + '|' + d['formID']
        kind[k] = d['kind']; name[k] = d['name']
        if d['effectColumn']:
            forms[k].add(d['effectColumn'])
both = [k for k, c in forms.items() if 'stealth_muffle' in c and 'movement_speed' in c]
print('muffle+speed:', len(both), collections.Counter(kind[k] for k in both), [name[k] for k in both[:8]])
multi = [k for k, c in forms.items() if len(c & HAND) >= 2]
print('>=2 hand fortify columns:', len(multi), collections.Counter(kind[k] for k in multi))
combo = collections.Counter(tuple(sorted(forms[k] & HAND)) for k in multi)
for c, n in combo.most_common(12):
    print('  ', n, c)
anyhand = [k for k, c in forms.items() if c & HAND]
print('any hand fortify column:', len(anyhand), collections.Counter(kind[k] for k in anyhand))
fv = [k for k, c in forms.items() if c & {'fortify_vital_health', 'fortify_vital_magicka', 'fortify_vital_stamina'}]
print('fortify_vital_* carriers:', len(fv), collections.Counter(kind[k] for k in fv))
rg = [k for k, c in forms.items() if c & {'regen_health', 'regen_magicka', 'regen_stamina'}]
print('regen_* carriers:', len(rg), collections.Counter(kind[k] for k in rg))
