import csv, collections
pairs = list(csv.DictReader(open('C:/Users/psuba/huginn/docs/architecture/9-data/buff-pairs.csv', encoding='utf8')))
L = {
    'sword+shield': {'loadout_one_handed', 'loadout_shield'},
    'sword+destruction': {'loadout_one_handed', 'loadout_destruction'},
    'sword+restoration': {'loadout_one_handed', 'loadout_restoration'},
    'dual swords': {'loadout_one_handed'},
    'destruction+restoration': {'loadout_destruction', 'loadout_restoration'},
    'destruction+conjuration': {'loadout_destruction', 'loadout_conjuration'},
    'dual destruction': {'loadout_destruction'},
    'greatsword': {'loadout_two_handed'},
    'bow': {'loadout_archery'},
    'staff+destruction': {'loadout_staff', 'loadout_destruction'},
    'shield+destruction': {'loadout_shield', 'loadout_destruction'},
    'quarterstaff': {'loadout_quarterstaff'},
    'fists': {'hands_empty'},
}
cols = []
for p in pairs:
    if p['column'] not in cols:
        cols.append(p['column'])
hands = lambda n: n.startswith('loadout_') or n == 'hands_empty'
print('net of +1 / -1 hand rows (main and edge +1, anti -1); only hand needs counted')
hdr = ['column'] + list(L)
print(' | '.join(h[:12] for h in hdr))
for c in cols:
    rs = [p for p in pairs if p['column'] == c and hands(p['need'])]
    if not rs:
        continue
    vals = []
    for name, s in L.items():
        v = sum((1 if p['sign'] == '+' else -1) for p in rs if p['need'] in s)
        vals.append(v)
    print(f'{c[:30]:30s} | ' + ' | '.join(f'{v:+d}'.rjust(4) for v in vals))
