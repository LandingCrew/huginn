"""Task 1 (coverage per column) and Task 8 (needs with no answer)."""
import sys; sys.path.insert(0, r'C:\Users\psuba\huginn\analysis\2026-10-10\dump\scripts')
from common import *
from collections import defaultdict, Counter
df = load()
first = df[(df.inScope == '1')]
forms = first[['formID', 'kindx', 'name', 'winningPlugin', 'cap']].copy()
forms['capd'] = forms.cap.map(parse_cap)
print('in-scope forms', len(forms), Counter(forms.kindx))
# cap presence per column per kind
pres = defaultdict(Counter); ex = defaultdict(list)
for f in forms.itertuples():
    for c in f.capd:
        pres[c][f.kindx] += 1
        if len(ex[c]) < 3: ex[c].append(f'{f.name} ({f.kindx} {f.formID})')
# kept-row presence (direct kept rows + payload rows under a kept wrapper)
s = df[df.item_inScope == '1']
kept = s[(s.effectKept == '1') & (s.effectColumn != '')]
keptforms = kept.groupby('effectColumn').formID.nunique()
# payload rows: wrapper row kept, payload route not helper and column set
pay = s[(s.payloadOf != '') & (s.effectColumn != '') & (~s.effectRoute.isin(['helper', 'unmapped']))]
wr = s[(s.payloadOf == '') & (s.effectKept == '1') & (s.effectRoute == 'wrapper')][['formID', 'effectIndex']]
pay = pay.merge(wr, left_on=['formID', 'payloadOf'], right_on=['formID', 'effectIndex'], suffixes=('', '_w'))
payforms = pay.groupby('effectColumn').formID.nunique()
rows = []
KINDS = ['Spell', 'Scroll', 'Staff', 'Potion', 'Poison', 'Food', 'Weapon', 'Armor', 'Ammo', 'SoulGem', 'Light']
for e in EFF:
    c = e['id']; p = pres.get(c, Counter())
    rows.append(dict(column=c, level=e['level'], family=e['family'], paired_needs='; '.join(PAIRS[c]), n_pairs=len(PAIRS[c]),
                     forms_in_cap=sum(p.values()), forms_kept_row=int(keptforms.get(c, 0)), forms_via_payload=int(payforms.get(c, 0)),
                     **{k: p.get(k, 0) for k in KINDS}, examples=' | '.join(ex.get(c, []))))
cov = pd.DataFrame(rows)
cov.to_csv(W + r'\coverage_by_column.csv', index=False)
effect_levels = ['family', 'specific', 'modifier']
un = cov[(cov.n_pairs == 0) & (cov.level.isin(['specific', 'family'])) & (cov.forms_in_cap > 0)].sort_values('forms_in_cap', ascending=False)
print('\n=== UNPAIRED effect columns (specific/family) by population ===')
print(un[['column', 'level', 'forms_in_cap', 'forms_kept_row'] + KINDS].to_string(index=False))
print('\n=== unpaired modifier/item/stat columns ===')
un2 = cov[(cov.n_pairs == 0) & (~cov.level.isin(['specific', 'family'])) & (cov.forms_in_cap > 0)].sort_values('forms_in_cap', ascending=False)
print(un2[['column', 'level', 'forms_in_cap'] + KINDS].to_string(index=False))
print('\n=== columns never present ===')
print(cov[cov.forms_in_cap == 0][['column', 'level', 'paired_needs']].to_string(index=False))
# family-level fallback: an unpaired specific whose family is paired
famp = {c: PAIRS.get(COLINFO[c]['family'], []) if COLINFO[c]['family'] else [] for c in COLINFO}
un['family_pairs'] = un.column.map(lambda c: '; '.join(famp.get(c, [])))
un.to_csv(W + r'\unpaired_columns.csv', index=False)
print('\nunpaired specifics whose family IS paired:')
print(un[un.family_pairs != ''][['column', 'forms_in_cap', 'family_pairs']].to_string(index=False))
# ---- Task 8: needs
needcols = defaultdict(list)
for c, ns in PAIRS.items():
    for n in ns: needcols[n].append(c)
RUNTIME = {'overshoot_health', 'overshoot_magicka', 'overshoot_stamina', 'school_fortified', 'ammo_matches_launcher', 'stack_count', 'weapon_charge'}
nrows = []
for n in NEEDS:
    nid = n['id']; cols = needcols.get(nid, [])
    fs = set(); bycol = {}
    for f in forms.itertuples():
        hit = [c for c in cols if c in f.capd]
        if hit: fs.add(f.formID)
    for c in cols: bycol[c] = sum(pres.get(c, Counter()).values())
    kinds = Counter(forms[forms.formID.isin(fs)].kindx) if fs else Counter()
    nrows.append(dict(need=nid, status=n['status'], paired_columns='; '.join(f'{c}({bycol[c]})' for c in cols), n_cols=len(cols),
                      runtime_only=all(c in RUNTIME for c in cols) and bool(cols), forms_answering=len(fs),
                      kinds='; '.join(f'{k}:{v}' for k, v in kinds.most_common()), obvious_effects=n['obvious_effects'][:120], notes=n['notes'][:160]))
nd = pd.DataFrame(nrows)
nd.to_csv(W + r'\needs_answerable.csv', index=False)
print('\n=== needs by answering forms ===')
print(nd.sort_values('forms_answering')[['need', 'n_cols', 'forms_answering', 'paired_columns', 'kinds']].to_string(index=False))
