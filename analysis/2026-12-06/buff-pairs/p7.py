import json
b = json.load(open('C:/Users/psuba/huginn/configs/Huginn_Bootstrap.json', encoding='utf8'))
NI = {n: i for i, n in enumerate(b['needs'])}
CI = {c: i for i, c in enumerate(b['cols'])}
T, P = b['theta'], b['theta_precision']
def th(n, c):
    return f"{T[NI[n]][CI[c]]:+.3f} (p{P[NI[n]][CI[c]]:.0f})"
print('family weights |theta|>0.25:')
for f in ['fortify_skill', 'fortify_combat', 'fortify_vital', 'regen', 'resist', 'defense', 'stealth', 'movement', 'utility', 'vision', 'restore']:
    j = CI[f]
    big = sorted(((T[i][j], n) for n, i in NI.items() if abs(T[i][j]) > 0.25), reverse=True)
    print(' ', f, ', '.join(f'{n} {t:+.2f}' for t, n in big))
checks = [
    ('magicka_deficit', 'fortify_vital_magicka'), ('health_deficit', 'fortify_vital_health'), ('stamina_deficit', 'fortify_vital_stamina'),
    ('fatigue', 'fortify_vital_stamina'), ('swimming', 'fortify_vital_stamina'), ('swimming', 'utility_water_breathing'),
    ('loadout_two_handed', 'fortify_vital_stamina'), ('magicka_burn', 'fortify_skill_destruction'), ('magicka_burn', 'fortify_skill'),
    ('enemy_close', 'fortify_skill_block'), ('sneak_detected', 'stealth_muffle'), ('poisoned', 'regen_health'), ('drain_health', 'regen_health'),
    ('drain_magicka', 'regen_magicka'), ('drain_stamina', 'regen_stamina'), ('vampire_sun_exposure', 'regen_health'),
    ('vampire_sun_exposure', 'stealth_invisibility'), ('enemy_count', 'stealth_invisibility'), ('target_archer', 'stealth_invisibility'),
    ('in_combat', 'stealth_invisibility'), ('loadout_staff', 'fortify_skill'), ('loadout_staff', 'fortify_skill_destruction'),
    ('combat_onset', 'fortify_skill'), ('boss_fight', 'fortify_skill'), ('in_combat', 'fortify_combat'), ('combat_onset', 'fortify_vital'),
    ('downtime', 'fortify_vital_health'), ('downtime', 'fortify_vital'), ('hunger', 'fortify_vital_health'), ('hunger', 'regen_magicka'),
    ('physical_damage_rate', 'defense_armor'), ('enemy_close', 'defense_armor'), ('physical_damage_rate', 'defense_reflect'),
    ('enemy_far', 'fortify_skill_archery'), ('enemy_close', 'fortify_skill_archery'), ('in_combat', 'movement_speed'), ('encumbrance', 'movement_speed'),
    ('in_combat', 'utility_carry_weight'), ('in_combat', 'fortify_skill_speech'), ('loadout_destruction', 'fortify_skill'),
    ('loadout_one_handed', 'fortify_skill'), ('loadout_archery', 'fortify_skill'), ('loadout_two_handed', 'fortify_skill'),
    ('loadout_shield', 'fortify_skill'), ('sneaking', 'fortify_skill'), ('falling', 'movement_jump_fall'), ('underwater', 'movement_water_walking'),
    ('hands_empty', 'fortify_combat_unarmed'), ('hands_empty', 'fortify_combat'), ('restore_pending_health', 'regen_health'), ('health_deficit', 'regen_health'),
    ('in_combat', 'regen_health'), ('combat_regen_ok', 'regen_health'), ('darkness', 'vision_night_eye'), ('in_combat', 'vision_night_eye'),
    ('enemy_casting', 'resist_magic'), ('target_caster', 'resist_magic'), ('enemy_casting_fire', 'resist_frost'), ('fire_damage_rate', 'resist_frost'),
    ('enemy_casting_fire', 'resist'), ('fire_damage_rate', 'resist'), ('in_combat', 'resist'), ('combat_onset', 'resist'),
    ('ally_injured', 'fortify_skill'), ('follower_present', 'fortify_skill_restoration'),
]
for n, c in checks:
    print(f'{n:25s} x {c:28s} {th(n, c)}')
print('kappa', b.get('kappa'), 'u0', b.get('u0'))
print('features', str(b.get('features'))[:400])
