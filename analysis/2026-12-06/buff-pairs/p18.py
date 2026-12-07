# own pickle written by p1.py in this scratchpad (trusted)
import json, sys, pickle, collections
S = 'C:/Users/psuba/AppData/Local/Temp/claude/s/894010474791/scratchpad/'
alch = pickle.load(open(S + 'alch.pkl', 'rb'))
names = {}
for d in alch:
    if d['kind'] == 'Potion':
        names.setdefault(d['formID'].upper(), d['name'])
LOAD = ['loadout_one_handed', 'loadout_two_handed', 'loadout_archery', 'loadout_staff', 'loadout_quarterstaff', 'loadout_shield', 'loadout_destruction', 'loadout_conjuration', 'loadout_restoration', 'loadout_alteration', 'loadout_illusion', 'hands_empty']
shown = collections.Counter(); ctxs = collections.Counter()
builds = set()
for p in sys.argv[1:]:
    with open(p, encoding='utf8') as f:
        needs = None
        for line in f:
            if line.startswith('{"t":"head"'):
                h = json.loads(line); needs = h['needs']; builds.add(h.get('build'))
            elif line.startswith('{"t":"ctx"') and needs:
                r = json.loads(line)
                n = {needs[i]: v for i, v in r['need']}
                comb = 'combat' if n.get('in_combat', 0) > 0.5 else 'calm'
                hands = '+'.join(x.replace('loadout_', '') for x in LOAD if n.get(x, 0) > 0.5) or '-'
                key = (comb, hands)
                ctxs[key] += 1
                for row in r.get('rows', []):
                    fl = row[5] if len(row) > 5 and isinstance(row[5], int) else 0
                    nm = names.get(row[0].upper(), '')
                    if fl & 16 and nm.startswith('Potion of Fortify') and 'Regeneration' not in nm and 'Health' not in nm and 'Magicka' not in nm and 'Stamina' not in nm:
                        shown[(comb, hands, nm.replace('Potion of Fortify ', '').split(' (')[0])] += 1
print(builds)
for k, v in sorted(ctxs.items(), key=lambda x: -x[1])[:12]:
    print('ctx', k, v)
for k, v in sorted(shown.items(), key=lambda x: -x[1])[:40]:
    print(v, k, f'{v / ctxs[k[:2]]:.0%} of those contexts')
tot = sum(v for k, v in ctxs.items() if k[0] == 'combat')
hyb = sum(v for k, v in ctxs.items() if k[0] == 'combat' and '+' in k[1])
print('combat contexts', tot, 'with two hand needs on', hyb)
for k, v in sorted(ctxs.items(), key=lambda x: -x[1]):
    if k[0] == 'combat':
        print('  ', k[1], v)
