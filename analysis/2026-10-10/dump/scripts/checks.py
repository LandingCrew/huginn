import sys; sys.path.insert(0, r'C:\Users\psuba\huginn\analysis\2026-10-10\dump\scripts')
from common import *
sys.stdout.reconfigure(encoding='utf-8')
df = load()
s = df[df.item_inScope == '1']
f1 = df[df.inScope == '1']
for n in ['Lightning Vortex', 'Frost Wall', 'Lightning Wall', 'Fire Wall', 'Wall of Flames']:
    for r in f1[f1.name == n].head(2).itertuples(): print(n, r.formID, r.kindx, r.cap[:300])
print('--- payload rows of Frost Wall')
fw = s[s.name == 'Frost Wall']
print(fw[['formID', 'effectIndex', 'effectFormID', 'effectName', 'magnitude', 'duration', 'area', 'effectColumn', 'effectRoute', 'effectKept', 'payloadOf']].head(12).to_string())
print('--- arch 2/3 rows (kept or payload)')
a = s[s.archetype.isin(['2', '3']) & (s.effectRoute != 'helper')]
print(a.groupby(['effectFormID', 'effectName', 'archetype', 'effectColumn', 'effectRoute']).agg(forms=('formID', 'nunique'), txt=('effectText', 'first')).sort_values('forms', ascending=False).head(30).to_string())
print('--- 8717D82B')
x = s[s.effectFormID == '8717D82B']
print(x[['detrimental', 'hostile', 'effectFlags', 'magnitude', 'effectConditions', 'kindx']].drop_duplicates().head(5).to_string())
print('--- 8719DC30 / 8D0060ED conds')
for fid in ['8719DC30', '8D0060ED', '8D00607E', '0005B452', '000F52AB']:
    x = s[s.effectFormID == fid]
    print(fid, x.effectName.iloc[0], 'flags', x.effectFlags.iloc[0], 'kept', x.effectKept.value_counts().to_dict(), x.effectConditions.value_counts().head(2).to_dict(), x.kindx.value_counts().to_dict())
