import pickle, collections, sys
rows = pickle.load(open('C:/Users/psuba/AppData/Local/Temp/claude/s/894010474791/scratchpad/alch.pkl', 'rb'))
kind = sys.argv[1]
only_kept = len(sys.argv) > 2
g = collections.defaultdict(lambda: {'forms': set(), 'ex': None, 'n': 0, 'mags': [], 'durs': [], 'kept': collections.Counter(), 'route': collections.Counter(), 'det': collections.Counter(), 'pl': set()})
for d in rows:
    if d['kind'] != kind:
        continue
    if d['payloadOf']:
        key = (d['effectColumn'] or '-', d['effectName'] + ' [payload]', d['archetype'], d['primaryAV'])
    else:
        key = (d['effectColumn'] or '-', d['effectName'], d['archetype'], d['primaryAV'])
    e = g[key]
    e['forms'].add(d['formID'] + d['plugin'])
    if d['playerCount'] not in ('', '0'):
        e['pl'].add(d['formID'])
    e['n'] += 1
    if e['ex'] is None or (d['playable'] == '1' and len(d['name']) < len(e['ex'])):
        e['ex'] = d['name']
    try:
        e['mags'].append(float(d['magnitude'])); e['durs'].append(float(d['duration']))
    except ValueError:
        pass
    e['kept'][d['effectKept']] += 1
    e['route'][d['effectRoute']] += 1
    e['det'][d['detrimental']] += 1
for k in sorted(g, key=lambda k: (k[0], -len(g[k]['forms']))):
    e = g[k]
    mg = sorted(e['mags']); du = sorted(e['durs'])
    med = lambda a: a[len(a)//2] if a else ''
    print(f"{k[0]:34s} | {k[1][:40]:40s} | a{k[2]:>3s} | {k[3][:22]:22s} | forms {len(e['forms']):3d} | held {len(e['pl'])} | mag~{med(mg)} dur~{med(du)} | kept {dict(e['kept'])} | route {dict(e['route'])} | det {dict(e['det'])} | ex {e['ex']}")
