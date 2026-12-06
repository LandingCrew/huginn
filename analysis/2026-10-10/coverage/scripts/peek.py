import csv, sys
csv.field_size_limit(10**8)
want = set(sys.argv[1].split(','))
with open(r'C:\Users\psuba\Documents\My Games\Skyrim.INI\SKSE\Huginn_All.csv', encoding='utf-8', errors='replace', newline='') as fh:
    for r in csv.DictReader(fh):
        if r['formID'] in want or r['effectFormID'] in want:
            print(r['kind'], r['formID'], r['winningPlugin'], r['name'], '| wt', r['weaponType'], '| ench', r['enchantment'], '| kw', r['keywords'][:400])
            print('   EFF', r['effectFormID'], r['effectName'], 'a', r['archetype'], r['primaryAV'], 'mag', r['magnitude'], 'dur', r['duration'], 'det', r['detrimental'], 'flags', r['effectFlags'], '| ekw', r['effectKeywords'], '| desc', r['effectDescription'][:300])
