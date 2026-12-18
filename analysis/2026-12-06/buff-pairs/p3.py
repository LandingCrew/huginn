# own pickle written by p1.py in this scratchpad (trusted)
import pickle, collections, sys
rows = pickle.load(open('C:/Users/psuba/AppData/Local/Temp/claude/s/894010474791/scratchpad/alch.pkl', 'rb'))
kind = sys.argv[1]
seen = set()
for d in rows:
    if d['kind'] != kind or d['detrimental'] == '1':
        continue
    key = (d['effectColumn'], d['effectName'], d['primaryAV'])
    if key in seen:
        continue
    seen.add(key)
    print(f"{d['effectColumn']} | {d['effectName']} | {d['primaryAV']} | {d['name']} [{d['plugin']}] | {d['effectText'][:220]} | cond: {d['effectConditions'][:150]} | scripts: {d['effectScripts'][:60]}")
