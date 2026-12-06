"""Tasks 5 (payloads), 6 (weapon sub-types), 7 (grading sanity per column)."""
import sys, re, math; sys.path.insert(0, r'C:\Users\psuba\huginn\analysis\2026-10-10\dump\scripts')
from common import *
from collections import Counter, defaultdict
sys.stdout.reconfigure(encoding='utf-8')
df = load()
s = df[(df.item_inScope == '1') & (df.effectFormID != '')].copy()
first = df[df.inScope == '1'].copy()
first['capd'] = first.cap.map(parse_cap)
def f(x):
    try: return float(x)
    except Exception: return 0.0
# ---------------- Task 5
print('=== Task 5: wrappers / payloads')
wrap = s[(s.payloadOf == '') & (s.effectRoute == 'wrapper')]
wk = wrap[wrap.effectKept == '1']
print('wrapper rows', len(wrap), 'forms', wrap.formID.nunique(), '| kept wrapper rows', len(wk), 'forms', wk.formID.nunique())
pay = s[s.payloadOf != '']
pk = pay.merge(wk[['formID', 'effectIndex', 'duration', 'magnitude', 'effectName', 'archetype', 'area']], left_on=['formID', 'payloadOf'],
               right_on=['formID', 'effectIndex'], suffixes=('', '_w'))
pk = pk[(pk.effectColumn != '') & (~pk.effectRoute.isin(['helper', 'unmapped']))]
pk['dw'] = pk.duration_w.map(f); pk['dp'] = pk.duration.map(f); pk['mp'] = pk.magnitude.map(f)
print('kept payload rows', len(pk), 'forms', pk.formID.nunique())
print('wrapper archetype:', Counter(pk.archetype_w))
print('payload duration <=1 while wrapper duration >=10:', ((pk.dp <= 1) & (pk.dw >= 10)).sum(), 'rows,', pk[(pk.dp <= 1) & (pk.dw >= 10)].formID.nunique(), 'forms')
print('wrapper duration quantiles', pk.dw.quantile([.1, .5, .9]).to_dict(), 'payload duration quantiles', pk.dp.quantile([.1, .5, .9]).to_dict())
print('payload columns (forms):'); print(pk.groupby('effectColumn').formID.nunique().sort_values(ascending=False).head(20).to_string())
pk['ratio'] = pk.dw / pk.dp.clip(lower=1)
ex = pk.sort_values('ratio', ascending=False).drop_duplicates('name')
print(ex[['name', 'kindx', 'effectName_w', 'dw', 'effectName', 'mp', 'dp', 'effectColumn']].head(15).to_string())
pk[['formID', 'name', 'kindx', 'effectName_w', 'dw', 'effectName', 'mp', 'dp', 'effectColumn', 'effectRoute']].to_csv(W + r'\payload_rows.csv', index=False)
# per column: payload-carrying forms' cap vs the column median
rows = []
for col, g in pk.groupby('effectColumn'):
    fids = set(g.formID)
    vals = [r.capd.get(col) for r in first[first.formID.isin(fids)].itertuples() if col in r.capd]
    allv = [d[col] for d in first.capd if col in d]
    if vals: rows.append(dict(column=col, payload_forms=len(fids), payload_median_cap=round(float(pd.Series(vals).median()), 3),
                              column_median_cap=round(float(pd.Series(allv).median()), 3), column_forms=len(allv)))
print(pd.DataFrame(rows).sort_values('payload_forms', ascending=False).to_string(index=False))
nop = wk[~wk.set_index(['formID', 'effectIndex']).index.isin(pay.set_index(['formID', 'payloadOf']).index)]
print('kept wrappers with NO payload rows (description route):', len(nop), 'forms', nop.formID.nunique(), Counter(nop.effectColumn).most_common(8))
# ---------------- Task 6
print('\n=== Task 6: weapon sub-types')
SUBS = [('quarterstaff', r'Quarterstaff|QtrStaff'), ('halberd', r'Halberd'), ('pike', r'Pike'), ('glaive', r'Glaive'), ('spear', r'Spear|Shortspear'),
        ('javelin', r'Javelin'), ('katana', r'Katana|Nodachi'), ('rapier', r'Rapier'), ('claw', r'Claw'), ('whip', r'Whip'), ('scimitar', r'Scimitar|CurvedSword|Saber'),
        ('shortsword', r'Shortsword|Wakizashi|Tanto'), ('club', r'Club'), ('scythe', r'Scythe|Warscythe|Sickle'), ('pickaxe', r'Pickaxe|Warpick'),
        ('hammer1h', r'OCF_WeapTypeHammer1H'), ('lance', r'Lance'), ('crescent', r'Crescent'), ('gun', r'Gun')]
w = first[(first.kind == 'Weapon') & (first.weaponType != '8')].copy()
WT = {'1': 'sword', '2': 'dagger', '3': 'war_axe', '4': 'mace', '5': 'greatsword', '6': 'battleaxe/warhammer', '7': 'bow', '9': 'crossbow'}
def sub(kws):
    ks = [k for k in kws.split(';') if 'WeapType' in k]
    for name, rx in SUBS:
        if any(re.search(rx, k) for k in ks): return name
    return ''
w['subt'] = w.keywords.map(sub)
w['typecol'] = w.capd.map(lambda d: next((c for c in d if c.startswith('weapon_type_')), '(none)'))
w['wt'] = w.weaponType.map(lambda x: WT.get(x, x))
t6 = w[w.subt != ''].groupby(['subt', 'typecol']).formID.count().unstack(fill_value=0)
t6['total'] = t6.sum(axis=1)
print(t6.sort_values('total', ascending=False).to_string())
print('\nweapons with a sub-type:', (w.subt != '').sum(), 'of', len(w))
w[['formID', 'name', 'weaponType', 'twoHanded', 'subt', 'typecol', 'damage', 'speed', 'reach']].to_csv(W + r'\weapon_subtypes.csv', index=False)
# damage/speed/reach medians: sub-type vs the vanilla type it lands in
for sb in ['quarterstaff', 'halberd', 'pike', 'spear', 'katana', 'rapier', 'claw', 'whip', 'javelin']:
    x = w[w.subt == sb]
    for tc, g in x.groupby('typecol'):
        base = w[(w.subt == '') & (w.typecol == tc)]
        if len(g) < 10 or base.empty: continue
        print(f'{sb:12s} -> {tc:24s} n={len(g):4d}  dmg {g.damage.map(f).median():5.1f} vs {base.damage.map(f).median():5.1f}  speed {g.speed.map(f).median():.2f} vs {base.speed.map(f).median():.2f}  reach {g.reach.map(f).median():.2f} vs {base.reach.map(f).median():.2f}  weapon_damage cap median {g.capd.map(lambda d: d.get("weapon_damage", 0)).median():.2f}')
# ---------------- Task 7
print('\n=== Task 7: grading per column x kind')
EFFECT = [e['id'] for e in EFF if e['level'] == 'specific']
recs = []
for c in EFFECT:
    sub_ = first[first.capd.map(lambda d: c in d)]
    if len(sub_) < 10: continue
    vals = sub_.capd.map(lambda d: d[c])
    byk = sub_.assign(v=vals).groupby('kindx').v.agg(['count', 'median'])
    dom = byk['count'].idxmax(); share = byk['count'].max() / len(sub_)
    row = dict(column=c, forms=len(sub_), dominant_kind=dom, dominant_share=round(share, 2))
    for kd in ['Spell', 'Scroll', 'Staff', 'Potion', 'Poison', 'Food', 'Weapon', 'Armor']:
        if kd in byk.index:
            row[f'{kd}_n'] = int(byk.loc[kd, 'count']); row[f'{kd}_med'] = round(float(byk.loc[kd, 'median']), 3)
    # concentration spells
    conc = sub_[(sub_.kindx == 'Spell') & (sub_.castingType == '2')]
    if len(conc): row['conc_spell_n'] = len(conc); row['conc_spell_med'] = round(float(conc.capd.map(lambda d: d[c]).median()), 3)
    meds = {kd: row.get(f'{kd}_med') for kd in ['Spell', 'Scroll', 'Staff', 'Potion', 'Poison', 'Food', 'Weapon', 'Armor'] if row.get(f'{kd}_n', 0) >= 5}
    if meds:
        row['spread'] = round(max(meds.values()) - min(meds.values()), 3)
        row['low_kind'] = min(meds, key=meds.get); row['high_kind'] = max(meds, key=meds.get)
    recs.append(row)
g7 = pd.DataFrame(recs).sort_values('spread', ascending=False)
g7.to_csv(W + r'\grading_by_column_kind.csv', index=False)
cols = ['column', 'forms', 'dominant_kind', 'dominant_share', 'spread', 'low_kind', 'high_kind', 'Spell_n', 'Spell_med', 'conc_spell_n', 'conc_spell_med', 'Staff_med', 'Potion_n', 'Potion_med', 'Food_med', 'Weapon_n', 'Weapon_med', 'Armor_n', 'Armor_med']
print(g7[[c for c in cols if c in g7.columns]].head(40).to_string(index=False))
# concentration vs fire-and-forget spells, damage columns
sp = first[first.kindx == 'Spell']
for c in ['damage_health_fire', 'damage_health_frost', 'damage_health_shock', 'restore_health', 'absorb_health', 'absorb_magicka', 'absorb_stamina', 'damage_magicka', 'damage_stamina']:
    a = sp[sp.capd.map(lambda d: c in d)]
    if a.empty: continue
    print(f'{c:22s} conc n={int((a.castingType=="2").sum()):3d} med={a[a.castingType=="2"].capd.map(lambda d: d[c]).median():.3f} | ff n={int((a.castingType=="1").sum()):3d} med={a[a.castingType=="1"].capd.map(lambda d: d[c]).median():.3f}')
