# own pickle written by p1.py in this scratchpad (trusted)
import json, sys, pickle, collections
S = 'C:/Users/psuba/AppData/Local/Temp/claude/s/894010474791/scratchpad/'
alch = pickle.load(open(S + 'alch.pkl', 'rb'))
names = {}
for d in alch:
    if d['kind'] == 'Potion':
        names.setdefault(d['formID'].upper(), d['name'])
WANT = ('fortify', 'regen', 'stealth', 'movement', 'utility', 'vision', 'defense', 'resist', 'restore')
votes = collections.defaultdict(collections.Counter)
for p in sys.argv[1:]:
    cols = None; caps = {}
    with open(p, encoding='utf8') as f:
        for line in f:
            if line.startswith('{"t":"head"'):
                h = json.loads(line); cols = h['cols']; caps = {}
            elif line.startswith('{"t":"cap"'):
                r = json.loads(line); caps[r['id']] = r['c']
            elif line.startswith('{"t":"ctx"'):
                r = json.loads(line)
                for row in r.get('rows', []):
                    fid = row[0].upper()
                    if fid in names and row[4] in caps:
                        c = tuple((cols[j], round(v, 2)) for j, v in caps[row[4]] if cols[j].startswith(WANT))
                        votes[fid][c] += 1
for fid in sorted(votes, key=lambda x: names[x]):
    c, n = votes[fid].most_common(1)[0]
    tot = sum(votes[fid].values())
    print(f'{names[fid]:55s} {n}/{tot} ', dict(c))
