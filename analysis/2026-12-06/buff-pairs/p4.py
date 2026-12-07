# own pickle written by p1.py in this scratchpad (trusted)
import pickle, collections, csv, sys
S = 'C:/Users/psuba/AppData/Local/Temp/claude/s/894010474791/scratchpad/'
rows = pickle.load(open(S + 'alch.pkl', 'rb'))
pairs = list(csv.DictReader(open('C:/Users/psuba/huginn/docs/architecture/9-data/buff-pairs.csv', encoding='utf8')))
paircols = {p['column'] for p in pairs}
kind = sys.argv[1]
items = collections.defaultdict(lambda: {'cols': set(), 'name': '', 'pl': '', 'held': False, 'capcols': {}})
for d in rows:
    if d['kind'] != kind:
        continue
    k = d['plugin'] + '|' + d['formID']
    it = items[k]
    it['name'] = d['name']; it['pl'] = d['plugin']
    if d['playerCount'] not in ('', '0'):
        it['held'] = True
    if d['effectKept'] == '1' and d['effectColumn'] and not d['effectColumn'].startswith('self_harm') and d['detrimental'] != '1':
        it['cols'].add(d['effectColumn'])
    if d['cap'] and not it['capcols']:
        for kv in d['cap'].split(';'):
            if '=' in kv:
                a, b = kv.split('='); it['capcols'][a] = float(b)
multi = collections.Counter()
ex = collections.defaultdict(list)
nmulti = 0
for k, it in items.items():
    bc = sorted(c for c in it['cols'] if c in paircols)
    allc = sorted(it['cols'])
    if len(bc) >= 2:
        nmulti += 1
        multi[tuple(bc)] += 1
        ex[tuple(bc)].append(it['name'] + ('*' if it['held'] else ''))
print(kind, 'items', len(items), 'with >=2 paired buff columns', nmulti)
for c, n in multi.most_common():
    print(n, ' + '.join(c), '|', '; '.join(sorted(set(ex[c]))[:6]))
# per-item cap of family vs specific for a couple
if kind == 'Potion':
    for k, it in items.items():
        if it['name'] in ('Welkynd Stone', 'Skooma', 'Potion of Larceny (Good)', 'Champion\'s Potion', 'The White Phial (Full)'):
            print(it['name'], {a: b for a, b in it['capcols'].items() if a.startswith(('fortify', 'regen', 'restore', 'resist', 'stealth', 'utility', 'movement'))})
