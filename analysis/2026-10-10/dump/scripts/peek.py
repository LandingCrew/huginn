import ctypes, pandas as pd
ctypes.windll.kernel32.SetPriorityClass(ctypes.windll.kernel32.GetCurrentProcess(), 0x40)
pd.set_option('display.width', 250); pd.set_option('display.max_columns', 30); pd.set_option('display.max_colwidth', 80)
df = pd.read_pickle(r'C:\Users\psuba\huginn\analysis\2026-10-10\dump\work\dump.pkl')
s = df[df.item_inScope=='1']
print('inscope rows', len(s), 'forms', s.formID.nunique())
print(pd.crosstab(s.effectRoute, s.effectKept))
pay = s[s.payloadOf!='']
print('payload rows', len(pay), 'forms', pay.formID.nunique())
print(pay[['kind','name','effectName','magnitude','duration','effectColumn','effectRoute','payloadSpell']].head(10))
c = s[s.effectConditions!='']
print('cond rows', len(c), 'kept', (c.effectKept=='1').sum())
print(c.effectConditions.str.slice(0,120).value_counts().head(25))
sc = s[s.effectScripts!='']
print('script rows', len(sc), (sc.effectKept=='1').sum())
print(sc.effectScripts.value_counts().head(20))
print(s[s.effectRoute==''][['kind','effectFormID','effectName']].head())
print(s[(s.effectRoute=='')&(s.effectFormID!='')][['kind','name','effectFormID','effectName','payloadOf']].head())
