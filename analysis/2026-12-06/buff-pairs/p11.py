# own pickle written by p1.py in this scratchpad (trusted)
import json, sys, pickle, collections
S = 'C:/Users/psuba/AppData/Local/Temp/claude/s/894010474791/scratchpad/'
alch = pickle.load(open(S + 'alch.pkl', 'rb'))
names = {}
for d in alch:
    names.setdefault(d['formID'].upper(), (d['kind'], d['name']))
WANT = ('fortify', 'regen', 'stealth', 'movement', 'utility_carry', 'utility_water', 'vision', 'defense', 'resist')
out = {}
for p in sys.argv[1:]:
    cols = None; caps = {}; seen = {}
    with open(p, encoding='utf8') as f:
        for line in f:
            if line.startswith('{"t":"head"'):
                h = json.loads(line); cols = h['cols']; caps = {}; seen = {}
            elif line.startswith('{"t":"cap"'):
                r = json.loads(line); caps[r['id']] = r['c']
            elif line.startswith('{"t":"ctx"'):
                r = json.loads(line)
                for row in r.get('rows', []):
                    fid = row[0].upper()
                    if fid in names and fid not in out:
                        cid = row[4]
                        if cid in caps:
                            c = {cols[j]: v for j, v in caps[cid] if any(cols[j].startswith(w) for w in WANT)}
                            out[fid] = (names[fid], c)
for fid, (nm, c) in sorted(out.items(), key=lambda x: x[1][0]):
    print(fid, nm, c)
