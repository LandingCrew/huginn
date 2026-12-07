import json, sys
fids = set(sys.argv[1].split(','))
for p in sys.argv[2:]:
    cols = None; caps = {}; got = {}
    with open(p, encoding='utf8') as f:
        for line in f:
            if line.startswith('{"t":"head"'):
                h = json.loads(line); cols = h['cols']; caps = {}
            elif line.startswith('{"t":"cap"'):
                r = json.loads(line); caps[r['id']] = r['c']
            elif line.startswith('{"t":"ctx"'):
                r = json.loads(line)
                for row in r.get('rows', []):
                    if row[0].upper() in fids and row[4] in caps:
                        c = tuple((cols[j], v) for j, v in caps[row[4]] if not cols[j].startswith(('delivery', 'timing', 'kind', 'consumable', 'gold', 'duration', 'stack', 'school')))
                        got.setdefault((row[0], c), 0)
                        got[(row[0], c)] += 1
    print(p.split('/')[-1])
    for k, n in got.items():
        print('  ', n, k)
