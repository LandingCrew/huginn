import json, sys, collections
p = sys.argv[1]
ts = collections.Counter(); ex = {}
with open(p, encoding='utf8') as f:
    for line in f:
        try:
            r = json.loads(line)
        except Exception:
            continue
        t = r.get('t'); ts[t] += 1
        if t not in ex:
            ex[t] = line[:700]
print(ts)
for t, l in ex.items():
    print('==', t, l)
