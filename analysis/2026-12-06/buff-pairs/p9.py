import json, sys
p = sys.argv[1]
n = 0
with open(p, encoding='utf8') as f:
    for line in f:
        if '"t":"dec"' in line and '"form":null' not in line:
            print(line[:3000]); n += 1
            if n >= 1:
                break
