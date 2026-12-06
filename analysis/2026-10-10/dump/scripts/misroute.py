"""Task 3: systematic misroutes. Python port of the rule tables' first-match logic (rule attribution)
plus an independent description classifier (port of DescSpec) to flag column/description disagreements."""
import sys, re; sys.path.insert(0, r'C:\Users\psuba\huginn\analysis\2026-10-10\dump\scripts')
from common import *
from collections import Counter, defaultdict
src = open(R + r'\src\core\EffectRules.cpp', encoding='utf-8').read()
def table(name):
    body = src[src.index(f'const Table& {name}()'):]
    body = body[:body.index('});')]
    return [(p, s) for p, s in re.findall(r'\{ R"re\((.*?)\)re", "([^"]+)" \}', body)]
KW = table('KwTable'); NAME = table('NameTable'); DESC = table('DescTable'); STRONG = table('StrongName')
def comp(t):
    out = []
    for p, s in t:
        try: out.append((re.compile(p), s, p))
        except re.error as e: print('bad', p, e); out.append((None, s, p))
    return out
KWc, NAMEc, DESCc, STRONGc = comp(KW), comp(NAME), comp(DESC), comp(STRONG)
def first(tbl, text):
    for rx, s, p in tbl:
        if rx is not None and rx.search(text): return s, p
    return None, None
def norm_desc(t):
    t = t.lower().replace('\r', ' ').replace('\n', ' ')
    t = re.sub(r'<[^>]*>', 'N', t)
    t = re.sub(r'(?<![A-Za-z0-9_])\d+(\.\d+)?', 'N', t)
    return t.strip()
def desc_spec(text):
    if not text.strip(): return None, None
    t = norm_desc(text)
    m = re.search(r'[.!;]\s', t)
    firsts = t[:m.start() + 1] if m else t
    for cand in ([firsts, t] if firsts != t else [t]):
        s, p = first(DESCc, cand)
        if s: return s, p
    return None, None
def spec_matches(spec, col):
    if spec in (None, 'NONE'): return None
    sp = spec
    if sp in ('DMG',): sp = 'damage'
    for a, b in (('_V', ''), ('MAGRES', 'resist_magic'), ('WEAK', 'weakness'), ('RES', 'resist'), ('SPEED', 'combat_weapon_speed'),
                 ('ATKDMG', 'combat_attack_damage'), ('SKILL', 'fortify_skill'), ('TAKEMORE', 'weakness_armor')):
        if sp.endswith(a) or sp == a: sp = sp[: len(sp) - len(a)] + b if sp.endswith(a) and a == '_V' else (b if sp == a else sp)
    sp = sp.rstrip('_')
    if col.startswith(sp) or sp.startswith(col): return True
    if sp in ('combat_weapon_speed', 'combat_attack_damage'): return 'combat' in col and sp.split('_', 1)[1] in col
    fam = lambda c: COLINFO.get(c, {}).get('family') or c.split('_')[0]
    if sp.split('_')[0] in ('damage', 'absorb') and col.split('_')[0] in ('damage', 'absorb'): return 'near'
    return False
df = load()
s = df[(df.item_inScope == '1') & (df.effectFormID != '') & (df.effectColumn != '') & (df.effectRoute.isin(['data', 'name', 'keyword', 'desc']))].copy()
s = s[(s.effectKept == '1') | (s.payloadOf != '')]
mg = s.groupby('effectFormID').agg(name=('effectName', 'first'), arch=('archetype', 'first'), av=('primaryAV', 'first'), col=('effectColumn', 'first'),
        route=('effectRoute', 'first'), kw=('effectKeywords', 'first'), desc=('effectDescription', 'first'), text=('effectText', 'first'),
        scripts=('effectScripts', 'first'), plugin=('effectPlugin', 'first'), forms=('formID', 'nunique'),
        ex=('name', lambda x: ' | '.join(list(dict.fromkeys(x))[:3]))).reset_index()
rules = []; dsp = []; agree = []
for r in mg.itertuples():
    if r.route == 'keyword': sp, p = first(KWc, r.kw); rule = f'kw:{p}'
    elif r.route == 'name':
        sp, p = first(STRONGc, r.name.lower()) if r.arch not in ('1',) else (None, None)
        if sp and sp in r.col or (sp and r.col.startswith(sp)): rule = f'strong:{p}'
        else: sp, p = first(NAMEc, r.name.lower()); rule = f'name:{p}'
    elif r.route == 'desc': sp, p = desc_spec(r.desc); rule = f'desc:{p}'
    else: rule = f'data:arch{r.arch}/{r.av or "-"}'
    rules.append(rule)
    ds, dp = desc_spec(r.desc)
    dsp.append(ds or '')
    agree.append(spec_matches(ds, r.col))
mg['rule'] = rules; mg['desc_spec'] = dsp; mg['agree'] = agree
mg.to_csv(W + r'\mgef_rules.csv', index=False)
bad = mg[mg.agree == False]
print('kept MGEFs', len(mg), 'with desc verdict', mg.agree.notna().sum(), 'disagree', len(bad), 'forms', bad.forms.sum())
grp = bad.groupby(['route', 'rule', 'col', 'desc_spec']).agg(mgefs=('effectFormID', 'count'), forms=('forms', 'sum'),
        ex=('name', lambda x: ' | '.join(list(x)[:3]))).sort_values('forms', ascending=False)
grp.to_csv(W + r'\misroute_groups.csv')
print(grp.head(70).to_string())
# route totals
print('\nper rule, forms disagreeing:')
print(bad.groupby('rule').forms.sum().sort_values(ascending=False).head(40).to_string())
