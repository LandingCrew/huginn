# own pickle written by p1.py in this scratchpad (trusted)
import pickle, collections, re
S = 'C:/Users/psuba/AppData/Local/Temp/claude/s/894010474791/scratchpad/'
rows = pickle.load(open(S + 'alch.pkl', 'rb'))
pat = re.compile(r'smith|enchant|alchem|heavy armor|light armor|night|detect|muffle|jump|weapon speed|attack speed|power attack|critical|sneak attack|bash', re.I)
hits = collections.Counter()
for d in rows:
    t = d['effectName'] + ' || ' + d['effectText']
    if pat.search(t):
        hits[(d['kind'], d['effectName'], d['effectColumn'], d['effectText'][:90])] += 1
for k, n in sorted(hits.items()):
    print(n, k)
print('--- poison with fortify')
for d in rows:
    if d['kind'] == 'Poison' and d['effectName'].startswith('Fortify'):
        print(d['name'], d['plugin'], d['effectName'], d['effectText'][:100], d['detrimental'], d['keywords'][:100])
print('--- potion keywords sample for the bard songs / taunts')
seen = set()
for d in rows:
    if d['kind'] == 'Potion' and d['plugin'] in ('SkyrimsGotTalent-Bards.esp', 'Taunt Your Enemies.esp') and d['name'] not in seen:
        seen.add(d['name']); print(d['name'], d['plugin'], d['playable'], d['value'], d['weight'], d['keywords'][:120])
