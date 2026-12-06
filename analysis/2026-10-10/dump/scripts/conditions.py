"""Task 4: conditional (perk/random/target/set-gated) and script-driven rows that count in cap(i)."""
import sys, re, math; sys.path.insert(0, r'C:\Users\psuba\huginn\analysis\2026-10-10\dump\scripts')
from common import *
from collections import Counter, defaultdict
sys.stdout.reconfigure(encoding='utf-8')
df = load()
s = df[(df.item_inScope == '1') & (df.effectFormID != '')].copy()
# kept direct rows; payload rows under a kept wrapper (raw class; zero-magnitude payload rows skipped: their final class is unknown here)
s['hidden'] = s.effectFlags.map(lambda f: (hexi(f) & 0x8000) != 0)
direct = s[(s.payloadOf == '') & (s.effectKept == '1') & (s.effectColumn != '')]
wr = s[(s.payloadOf == '') & (s.effectKept == '1') & (s.effectRoute == 'wrapper')][['formID', 'effectIndex']]
pay = s[(s.payloadOf != '') & (s.effectColumn != '') & (~s.effectRoute.isin(['helper', 'unmapped'])) & (s.magnitude != '0')]
pay = pay.merge(wr, left_on=['formID', 'payloadOf'], right_on=['formID', 'effectIndex'], suffixes=('', '_w')).drop(columns=['effectIndex_w'])
pay['hidden'] = False
k = pd.concat([direct, pay], ignore_index=True)
POS = [
    ('perk', re.compile(r'(?<![A-Za-z])(T\.)?HasPerk\([^)]*\)==1')),
    ('random', re.compile(r'GetRandomPercent')),
    ('target_family', re.compile(r'(HasKeyword\((ActorType\w+|Vampire|IsBeastRace)\)==1|IsUndead\(\)==1|GetIsRace\([^)]*\)==1|HasKeyword\(ActorType\w+\)!=0)')),
    ('set_equip', re.compile(r'WornApparelHasKeywordCount|WornHasKeyword\([^)]*\)==1|GetEquipped|IsWeaponMagicOut|GetEquippedItemType')),
    ('situational', re.compile(r'IsSneaking|GetCombatState|IsInCombat|GetCurrentTime|IsSwimming|GetInCurrentLoc|GetActorValuePercent|EffectWasDualCast|IsPowerAttacking|IsBlocking|GetSitting|GetDayOfWeek|IsRaining|GetWeather|IsInInterior|GetLightLevel|IsSprinting|IsTalking|GetKnockedState|IsBleedingOut|GetDistance')),
    ('global', re.compile(r'GetGlobalValue')),
    ('absorb_av', re.compile(r'GetActorValue\(AbsorbChance\)>')),
]
def gates(c):
    if not c: return ()
    return tuple(n for n, rx in POS if rx.search(c))
k['gates'] = k.effectConditions.map(gates)
k['gated'] = k.gates.map(bool)
def rule(col):
    if col.startswith(('restore_', 'damage_', 'absorb_', 'self_harm_')): return 'A'
    if col.startswith(('fortify_vital_', 'regen_', 'drain_vital_', 'weaken_regen_', 'resist_', 'weakness_', 'fortify_skill_', 'fortify_combat_', 'weaken_combat_', 'defense_')) or col in ('movement_speed', 'utility_carry_weight', 'drain_skill'):
        return 'L'
    if col.startswith('influence_') or col in ('control_stagger', 'control_slow', 'summon_reanimate', 'utility_unlock'): return 'G'
    return 'P'
def f(x):
    try: return float(x)
    except Exception: return 0.0
const_kinds = {'Armor'}
def raw(r):
    m, d = abs(f(r.magnitude)), min(f(r.duration), 3600)
    ru = rule(r.effectColumn)
    if ru == 'A': return m * max(d, 1)
    if ru == 'L': return m if (r.kindx in const_kinds or r.castingType == '0' or r.enchantCasting == '0' or d == 0) else m * d / 3600
    if ru == 'G': return m
    return 1.0 if d == 0 else math.log1p(d) / math.log1p(3600)
k['raw'] = [raw(r) for r in k.itertuples()]
print('kept rows', len(k), 'gated', k.gated.sum(), 'forms with a gated kept row', k[k.gated].formID.nunique())
gc = Counter(g for gs in k[k.gated].gates for g in gs)
print('gate atoms on kept rows:', gc)
print('forms by gate type:', {g: k[k.gates.map(lambda t: g in t)].formID.nunique() for g in gc})
res = []
for (fid, col), g in k.groupby(['formID', 'effectColumn']):
    el = g[~g.hidden] if (~g.hidden).any() else g
    ung = el[~el.gated]; gat = el[el.gated]
    if gat.empty: continue
    kind = 'presence' if ung.empty else ('magnitude' if gat.raw.max() > ung.raw.max() * 1.0001 else None)
    if kind is None: continue
    top = gat.loc[gat.raw.idxmax()]
    res.append(dict(formID=fid, name=top['name'], kindx=top.kindx, column=col, inflation=kind, gates='+'.join(sorted(set(x for t in gat.gates for x in t))),
                    hidden=bool(top.hidden), gated_raw=round(gat.raw.max(), 3), ungated_raw=round(ung.raw.max(), 3) if not ung.empty else 0,
                    effect=f"{top.effectName} ({top.effectFormID})", cond=top.effectConditions[:140], text=top.effectText[:120]))
inf = pd.DataFrame(res)
inf.to_csv(W + r'\conditional_inflation.csv', index=False)
print('\n(form,column) pairs inflated by gated rows:', len(inf), 'forms', inf.formID.nunique())
print(inf.groupby('inflation').formID.nunique())
print('\nby gate x inflation (forms)'); print(inf.groupby(['gates', 'inflation']).formID.nunique().sort_values(ascending=False).head(20))
print('\nby column (forms, presence-only)'); print(inf[inf.inflation == 'presence'].groupby('column').formID.nunique().sort_values(ascending=False).head(25))
print('\nby column (forms, magnitude)'); print(inf[inf.inflation == 'magnitude'].groupby('column').formID.nunique().sort_values(ascending=False).head(15))
print('\nby kind'); print(inf.groupby(['kindx']).formID.nunique().sort_values(ascending=False))
print('\nby effect (forms)'); print(inf.groupby(['effect', 'column', 'gates', 'inflation']).formID.nunique().sort_values(ascending=False).head(40).to_string())
eff_cols = lambda c: COLINFO.get(c, {}).get('level') == 'specific'
allc = k[k.effectColumn.map(eff_cols)].groupby('formID').effectColumn.apply(set)
pres = inf[inf.inflation == 'presence'].groupby('formID').column.apply(set)
only = [fid for fid, cs in pres.items() if cs >= allc.get(fid, set())]
print('\nforms whose EVERY specific effect column comes from gated rows only:', len(only))
pd.Series(only).to_csv(W + r'\forms_all_columns_gated.csv', index=False)
# ---- scripts
sc = k[(k.archetype == '1') & (k.effectScripts != '')].copy()
sc['graded'] = sc.effectColumn.map(lambda c: rule(c) in 'ALG')
sc['mag'] = sc.magnitude.map(f)
sc['shows_mag'] = sc.effectDescription.str.contains('<mag>', case=False, regex=False)
sc['desc_num'] = sc.effectText.str.extract(r'(\d+(?:\.\d+)?)')[0]
g2 = sc[sc.graded & (sc.mag > 0)]
print('\nscript-archetype kept rows', len(sc), 'forms', sc.formID.nunique(), '| graded with mag>0:', len(g2), 'forms', g2.formID.nunique())
nm = g2[~g2.shows_mag]
print('  ... whose description does not show <mag>:', len(nm), 'forms', nm.formID.nunique())
mism = nm[nm.desc_num.notna() & (nm.desc_num.astype(float) != nm.mag)]
print('  ... and states a different number:', len(mism), 'forms', mism.formID.nunique())
print(nm.groupby(['effectFormID', 'effectName', 'effectColumn', 'effectScripts']).agg(forms=('formID', 'nunique'), mag=('magnitude', 'first'), txt=('effectText', 'first')).sort_values('forms', ascending=False).head(30).to_string())
nm.to_csv(W + r'\script_rows_magnitude_not_shown.csv', index=False)
z = sc[sc.graded & (sc.mag == 0)]
print('\nscript rows graded with magnitude 0 (neutral 0.5):', len(z), 'forms', z.formID.nunique())
print(z.groupby('effectColumn').formID.nunique().sort_values(ascending=False).head(15))
