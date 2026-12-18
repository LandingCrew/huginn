# own pickle written by p1.py in this scratchpad (trusted)
import pickle, sys
S = 'C:/Users/psuba/AppData/Local/Temp/claude/s/894010474791/scratchpad/'
rows = pickle.load(open(S + 'alch.pkl', 'rb'))
names = sys.argv[1:]
for d in rows:
    if d['name'] in names:
        print(d['kind'], d['name'], d['effectIndex'], d['effectName'], d['magnitude'], d['duration'], d['effectColumn'], d['effectKept'])
        print('    cap:', d['cap'])
