import csv, sys
P = 'C:/Users/psuba/Documents/My Games/Skyrim.INI/SKSE/Huginn_All.csv'
want = set(sys.argv[1].split(','))
with open(P, encoding='utf8', errors='replace', newline='') as f:
    for d in csv.DictReader(f):
        if d['formID'] in want or d['name'] in want:
            print(d['kind'], d['formID'], d['name'], '|', d['effectName'], d['primaryAV'], d['magnitude'], d['duration'], d['detrimental'], '|', d['effectColumn'], d['effectKept'], '|', d['effectText'][:120])
