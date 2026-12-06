"""Task 2: unmapped / dropped effect rows over in-scope forms."""
import sys, re; sys.path.insert(0, r'C:\Users\psuba\huginn\analysis\2026-10-10\dump\scripts')
from common import *
from collections import Counter
df = load()
s = df[(df.item_inScope == '1') & (df.effectFormID != '') & (df.payloadOf == '')].copy()
s['hidden'] = s.effectFlags.map(lambda f: (hexi(f) & 0x8000) != 0)
vis = s[~s.hidden]
um = vis[(vis.effectKept == '0') & (vis.effectRoute.isin(['unmapped', 'wrapper']))].copy()
print('visible rows', len(vis), 'visible unmapped rows', len(um), 'forms with >=1', um.formID.nunique())
print(um.effectRoute.value_counts())
# hidden rows with a column that were dropped
hd = s[s.hidden & (s.effectKept == '0') & (s.effectColumn != '') & (s.effectRoute != 'helper')]
print('hidden mapped-but-dropped rows', len(hd), 'forms', hd.formID.nunique())
print(hd.effectColumn.value_counts().head(15))
def kwfam(k):
    out = set()
    for x in k.split(';'):
        if not x: continue
        m = re.match(r'^([A-Za-z]+_[A-Za-z]+|[A-Za-z]+?)(?=[A-Z_]|$)', x)
        p = x.split('_')[0] if '_' in x else re.match(r'[A-Z]?[a-z]+', x).group(0) if re.match(r'[A-Z]?[a-z]+', x) else x
        out.add(p)
    return ';'.join(sorted(out)) or '(none)'
um['kwfam'] = um.effectKeywords.map(kwfam)
um['has_script'] = um.effectScripts != ''
um['has_desc'] = um.effectDescription.str.strip() != ''
g = um.groupby(['effectFormID']).agg(effectName=('effectName', 'first'), archetype=('archetype', 'first'), primaryAV=('primaryAV', 'first'),
    effectPlugin=('effectPlugin', 'first'), route=('effectRoute', 'first'), forms=('formID', 'nunique'),
    kinds=('kindx', lambda x: ';'.join(f'{k}:{v}' for k, v in Counter(x).most_common())),
    winning=('winningPlugin', lambda x: ';'.join(k for k, v in Counter(x).most_common(2))),
    kw=('effectKeywords', 'first'), scripts=('effectScripts', 'first'), desc=('effectText', 'first'),
    ex=('name', lambda x: ' | '.join(list(dict.fromkeys(x))[:3]))).sort_values('forms', ascending=False)
g.to_csv(W + r'\unmapped_mgefs.csv')
print('\nunique unmapped MGEFs', len(g))
print(g.head(40)[['effectName', 'archetype', 'primaryAV', 'effectPlugin', 'route', 'forms', 'kinds', 'scripts', 'ex']].to_string())
print('\n-- by archetype (forms)'); print(um.groupby('archetype').formID.nunique().sort_values(ascending=False).head(15))
print('\n-- by effectPlugin (forms)'); print(um.groupby('effectPlugin').formID.nunique().sort_values(ascending=False).head(20))
print('\n-- by winningPlugin (forms)'); print(um.groupby('winningPlugin').formID.nunique().sort_values(ascending=False).head(20))
print('\n-- by kind (forms)'); print(um.groupby('kindx').formID.nunique().sort_values(ascending=False))
print('\n-- script-only (no desc) vs desc'); print(um.groupby(['has_script', 'has_desc']).formID.nunique())
kf = Counter()
for k, f in zip(um.kwfam, um.formID): pass
x = um[['formID', 'kwfam']].drop_duplicates()
print('\n-- by keyword family set (forms)'); print(x.kwfam.value_counts().head(20))
# forms with NO kept visible row at all (item-level unmapped)
first = df[df.inScope == '1'][['formID', 'kindx', 'name', 'cap']]
noeff = first[first.cap.map(lambda c: not any(k for k in parse_cap(c) if COLINFO.get(k, {}).get('level') in ('specific', 'family')))]
haseff = set(s.formID)
noeff2 = noeff[noeff.formID.isin(haseff)]
print('\nforms that HAVE effect rows but no effect column in cap:', len(noeff2), Counter(noeff2.kindx))
noeff2.to_csv(W + r'\forms_effects_but_no_effect_column.csv', index=False)
print(noeff2.head(30).to_string(index=False))
