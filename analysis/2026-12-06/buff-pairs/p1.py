import csv, sys, collections, pickle
P = 'C:/Users/psuba/Documents/My Games/Skyrim.INI/SKSE/Huginn_All.csv'
csv.field_size_limit(10**8)
kinds = collections.Counter()
rows = []
with open(P, encoding='utf8', errors='replace', newline='') as f:
    r = csv.DictReader(f)
    print(r.fieldnames)
    for d in r:
        kinds[d['kind']] += 1
        if d['kind'] in ('Potion', 'Food', 'Poison', 'Ingredient'):
            rows.append(d)
print(kinds)
pickle.dump(rows, open('C:/Users/psuba/AppData/Local/Temp/claude/s/894010474791/scratchpad/alch.pkl', 'wb'))
print(len(rows))
print(rows[0])
