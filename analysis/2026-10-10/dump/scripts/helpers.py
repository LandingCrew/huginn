import sys; sys.path.insert(0, r'C:\Users\psuba\huginn\analysis\2026-10-10\dump\scripts')
from common import *
df = load()
s = df[(df.item_inScope == '1') & (df.effectFormID != '') & (df.payloadOf == '')].copy()
s['hidden'] = s.effectFlags.map(lambda f: (hexi(f) & 0x8000) != 0)
h = s[(~s.hidden) & (s.effectRoute == 'helper')]
print('visible helper rows', len(h), 'forms', h.formID.nunique())
g = h.groupby(['effectName']).agg(forms=('formID', 'nunique'), arch=('archetype', 'first'), av=('primaryAV', 'first'), desc=('effectText', 'first'), ex=('name', 'first')).sort_values('forms', ascending=False)
print(g.head(40).to_string())
# forms whose only visible effect rows are helpers (so nothing describes them)
