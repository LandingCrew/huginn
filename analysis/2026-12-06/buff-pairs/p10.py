import json, sys
p = sys.argv[1]
with open(p, encoding='utf8') as f:
    for line in f:
        if '"t":"ctx"' in line:
            r = json.loads(line)
            for k, v in r.items():
                print(k, ':', str(v)[:600])
            break
