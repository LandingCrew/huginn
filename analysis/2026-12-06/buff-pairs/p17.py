import csv, collections
pairs = list(csv.DictReader(open('C:/Users/psuba/huginn/docs/architecture/9-data/buff-pairs.csv', encoding='utf8')))
print('rows', len(pairs), collections.Counter(p['role'] for p in pairs))
NOPOT = {'fortify_skill_heavy_armor', 'fortify_skill_light_armor', 'fortify_skill_smithing', 'fortify_skill_enchanting', 'fortify_skill_alchemy',
         'fortify_combat_weapon_speed', 'fortify_combat_power_attack', 'fortify_combat_armor_penetration', 'fortify_combat_crit', 'fortify_combat_bash',
         'fortify_combat_sneak_attack', 'stealth_muffle', 'vision_night_eye', 'vision_detect_life'}
DEADNEED = {'sneak_detected', 'target_stamina_low', 'loadout_quarterstaff'}
a = [p for p in pairs if p['column'] in NOPOT]
b = [p for p in pairs if p['need'] in DEADNEED]
print('rows on columns no potion carries', len(a), collections.Counter(p['column'] for p in a))
print('rows on needs that read 0 / not in bootstrap', len(b), [(p['column'], p['need']) for p in b])
hand = lambda n: n.startswith('loadout_') or n == 'hands_empty'
HANDCOL = {'fortify_skill_' + s for s in ['destruction', 'conjuration', 'restoration', 'alteration', 'illusion', 'archery', 'one_handed', 'two_handed', 'block']} | {c for c in {p['column'] for p in pairs} if c.startswith('fortify_combat_')}
e = [p for p in pairs if p['role'] == 'edge' and p['column'] in HANDCOL and not hand(p['need'])]
print('hand-specific column, non-hand edge (not gated by the hand in a linear sum):', len(e))
for p in e:
    print('  ', p['column'], p['need'], p['theta_now'])
print('agrees', collections.Counter((p['role'], p['agrees_now']) for p in pairs))
