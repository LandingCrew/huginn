"""Draft: the buff potions' positive and negative need pairs, with the bootstrap's current theta.

usage: python -I tools/needs/buff_pairs.py . docs/architecture/9-data/buff-pairs.csv
"""
import csv
import json
import sys
from pathlib import Path

repo = Path(sys.argv[1])
boot = json.loads((repo / 'configs' / 'Huginn_Bootstrap.json').read_text(encoding='utf8'))
NI = {n: i for i, n in enumerate(boot['needs'])}
CI = {c: i for i, c in enumerate(boot['cols'])}
T, P = boot['theta'], boot['theta_precision']

SPELL = ['loadout_destruction', 'loadout_conjuration', 'loadout_restoration', 'loadout_alteration', 'loadout_illusion']
MELEE = ['loadout_one_handed', 'loadout_two_handed']
ARCH = ['loadout_archery']
ALL_LOAD = SPELL + MELEE + ARCH + ['loadout_shield', 'loadout_staff']

# (column, sign, need, role, note). role: main = the one-to-one pair; edge = a case on top;
# anti = the anticorrelation (the potion is wrong here).
P_ = []


def pair(col, sign, need, role, note=''):
    P_.append((col, sign, need, role, note))


def skill(col, main, edges=(), anti=(), anti_note='a different hand'):
    pair(col, '+', main, 'main', 'the skill in hand')
    for n, note in edges:
        pair(col, '+', n, 'edge', note)
    for n in anti:
        if n != main:
            pair(col, '-', n, 'anti', anti_note)


# The weapon and spell skills: the hand decides; every other hand is a negative.
for school in ['destruction', 'conjuration', 'restoration', 'alteration', 'illusion']:
    edges = []
    if school == 'destruction':
        edges = [('boss_fight', 'a long fight while slinging (only with the school in hand: rides on the main pair)')]
    if school == 'conjuration':
        edges = [('combat_onset', 'summon before the fight (with conjuration in hand)')]
    if school == 'restoration':
        edges = [('ally_injured', 'stronger heal-other with a restoration spell in hand')]
    if school == 'illusion':
        edges = [('sneak_detected', 'invisibility / muffle are illusion'), ('enemy_count', 'mass calm / fear')]
    skill(f'fortify_skill_{school}', f'loadout_{school}', edges, MELEE + ARCH + [s for s in SPELL if s != f'loadout_{school}'])
skill('fortify_skill_archery', 'loadout_archery',
      [('mounted', 'bow on horseback'), ('enemy_far', 'ranged fight (rides on the bow)')],
      SPELL + MELEE + ['enemy_close'])
skill('fortify_skill_one_handed', 'loadout_one_handed', [('sneaking', 'dagger sneak attack')], SPELL + ARCH + ['loadout_two_handed'])
skill('fortify_skill_two_handed', 'loadout_two_handed', [('loadout_quarterstaff', 'QUESTION: does a quarterstaff train Two-Handed on LoreRim?')],
      SPELL + ARCH + ['loadout_one_handed'])
skill('fortify_skill_block', 'loadout_shield', [('target_archer', 'block arrows'), ('physical_damage_rate', 'taking hits with a shield up')],
      ARCH + ['loadout_two_handed'] + SPELL, 'no shield to block with')
# Armour skills: no need says what armour is worn (gap).
for a in ['heavy_armor', 'light_armor']:
    pair(f'fortify_skill_{a}', '+', 'physical_damage_rate', 'main', f'GAP: no need for "wearing {a.replace("_", " ")}"; this fires for either armour')
    pair(f'fortify_skill_{a}', '+', 'boss_fight', 'edge', 'long fight')
# Out of combat: the situation decides; a fight is the negative.
pair('fortify_skill_sneak', '+', 'sneaking', 'main', 'crouched')
pair('fortify_skill_sneak', '+', 'sneak_detected', 'edge', 'the eye is opening')
pair('fortify_skill_sneak', '-', 'in_combat', 'anti', 'already found')
pair('fortify_skill_lockpicking', '+', 'lock_in_crosshair', 'main', 'scoped need since 0.24.43 (already one-to-one)')
pair('fortify_skill_lockpicking', '-', 'in_combat', 'anti', 'no time to pick')
pair('fortify_skill_pickpocket', '+', 'sneaking', 'main', 'GAP: no "NPC in crosshair while sneaking" need; sneaking is the nearest')
pair('fortify_skill_pickpocket', '-', 'in_combat', 'anti', '')
pair('fortify_skill_speech', '+', 'merchant_in_crosshair', 'main', 'Fortify Barter / Speech before trading')
pair('fortify_skill_speech', '-', 'in_combat', 'anti', '')
for st in ['smithing', 'enchanting', 'alchemy']:
    pair(f'fortify_skill_{st}', '+', f'workstation_{st}', 'main', 'at the matching bench')
    for other in ['smithing', 'enchanting', 'alchemy']:
        if other != st:
            pair(f'fortify_skill_{st}', '-', f'workstation_{other}', 'anti', 'the wrong bench')
    pair(f'fortify_skill_{st}', '-', 'in_combat', 'anti', '')
# Combat fortifies: the hand decides too.
for c, main, edges, anti in [
    ('attack_damage', MELEE, [('boss_fight', 'long fight')], SPELL),
    ('weapon_speed', MELEE, [], SPELL + ARCH),
    ('power_attack', ['loadout_two_handed'], [('target_stamina_low', 'stagger a tired target')], SPELL + ARCH),
    ('armor_penetration', MELEE, [('boss_fight', 'armoured boss')], SPELL),
    ('crit', MELEE + ARCH, [], SPELL),
    ('bash', ['loadout_shield'], [('enemy_close', 'in bash reach')], SPELL + ARCH),
    ('unarmed', ['hands_empty'], [], ALL_LOAD),
    ('sneak_attack', ['sneaking'], [], ['in_combat']),
]:
    col = f'fortify_combat_{c}'
    for m in main:
        pair(col, '+', m, 'main', 'the hand that uses it')
    for n, note in edges:
        pair(col, '+', n, 'edge', note)
    for n in anti:
        pair(col, '-', n, 'anti', 'a hand that cannot use it')
# Bigger pool: a long or heavy fight with that resource's hand; not for the instant refill.
for v, hands, burn in [('health', [], None), ('magicka', SPELL, 'magicka_burn'), ('stamina', MELEE + ['loadout_shield'], 'stamina_burn')]:
    col = f'fortify_vital_{v}'
    if burn:
        pair(col, '+', burn, 'main', 'spending faster than it comes back: a bigger pool')
    else:
        pair(col, '+', 'boss_fight', 'main', 'a long fight: a bigger pool')
    for h in hands:
        pair(col, '+', h, 'edge', f'the hand that spends {v}')
    pair(col, '+', 'boss_fight', 'edge', 'long fight') if burn else None
    pair(col, '+', 'enemy_count', 'edge', 'a big fight')
    other = {'health': [], 'magicka': MELEE + ARCH, 'stamina': SPELL}[v]
    for h in other:
        pair(col, '-', h, 'anti', f'this hand does not spend {v}')
    pair(col, '-', 'downtime', 'anti', 'nothing to spend it on')
# Regen: a slow refill, so calm or a long fight; not when a restore is already pending.
for v, hands, burn in [('health', [], None), ('magicka', SPELL, 'magicka_burn'), ('stamina', MELEE, 'stamina_burn')]:
    col = f'regen_{v}'
    pair(col, '+', f'{v}_deficit', 'main', 'missing some, no hurry')
    if burn:
        pair(col, '+', burn, 'edge', 'a long fight that keeps draining')
    for h in hands:
        pair(col, '+', h, 'edge', f'the hand that spends {v}')
    pair(col, '+', 'combat_ended_recent', 'edge', 'top off after the fight')
    pair(col, '+', 'regen_suppressed', 'edge', 'natural regen is off')
    pair(col, '-', f'restore_pending_{v}', 'anti', 'already being refilled')
    if v == 'health':
        pair(col, '-', 'health_falling', 'anti', 'too slow: dying now wants Restore Health')
    if v == 'magicka':
        for h in MELEE + ARCH:
            pair(col, '-', h, 'anti', 'this hand does not spend magicka')
    if v == 'stamina':
        for h in SPELL:
            pair(col, '-', h, 'anti', 'this hand does not spend stamina')
# Other buffs a potion carries.
for col, sign, need, role, note in [
    ('movement_speed', '+', 'encumbrance', 'main', 'GAP: no "travelling" need; heavy load is the nearest'),
    ('movement_speed', '-', 'sneaking', 'anti', ''),
    ('movement_jump_fall', '+', 'drop_ahead', 'main', 'slow fall; GAP: Fortify Jump has no need (climbing)'),
    ('movement_jump_fall', '+', 'falling', 'edge', ''),
    ('movement_water_walking', '+', 'deep_water_ahead', 'main', ''),
    ('movement_water_walking', '-', 'underwater', 'anti', 'too late'),
    ('utility_water_breathing', '+', 'underwater', 'main', ''),
    ('utility_water_breathing', '+', 'deep_water_ahead', 'edge', 'before the dive'),
    ('utility_carry_weight', '+', 'encumbrance', 'main', ''),
    ('utility_carry_weight', '-', 'in_combat', 'anti', ''),
    ('stealth_invisibility', '+', 'sneak_detected', 'main', ''),
    ('stealth_invisibility', '+', 'sneaking', 'edge', ''),
    ('stealth_muffle', '+', 'sneaking', 'main', ''),
    ('stealth_muffle', '-', 'in_combat', 'anti', ''),
    ('vision_night_eye', '+', 'darkness', 'main', ''),
    ('vision_night_eye', '-', 'in_combat', 'anti', 'QUESTION: keep? a dark fight may want it'),
    ('vision_detect_life', '+', 'sneaking', 'main', ''),
]:
    pair(col, sign, need, role, note)

rows = []
for col, sign, need, role, note in P_:
    have = need in NI and col in CI
    th = T[NI[need]][CI[col]] if have else None
    pr = P[NI[need]][CI[col]] if have else None
    if need not in NI:
        note = (note + '; ' if note else '') + f'need "{need}" not in the bootstrap'
    if col not in CI:
        note = (note + '; ' if note else '') + f'column "{col}" not in the bootstrap'
    agrees = '' if th is None else ('yes' if (th > 0.2 if sign == '+' else th < -0.2) else ('weak' if (th > 0 if sign == '+' else th < 0) else 'NO'))
    rows.append({'column': col, 'sign': sign, 'need': need, 'role': role,
                 'theta_now': '' if th is None else f'{th:+.3f}', 'precision_now': '' if pr is None else f'{pr:.0f}',
                 'agrees_now': agrees, 'note': note})
# The family-level lift that cancels the one-to-one today: every need's weight on the family column.
fam = []
for f in ['fortify_skill', 'fortify_combat', 'fortify_vital', 'regen']:
    j = CI[f]
    big = sorted(((T[i][j], n) for n, i in NI.items() if abs(T[i][j]) > 0.25), reverse=True)
    fam.append((f, big))
out = Path(sys.argv[2])
with out.open('w', newline='', encoding='utf8') as fh:
    w = csv.DictWriter(fh, fieldnames=list(rows[0]))
    w.writeheader()
    w.writerows(rows)
from collections import Counter
print(len(rows), 'pairs;', Counter(r['role'] for r in rows), Counter(r['agrees_now'] for r in rows))
print('\nfamily-level weights over 0.25 (lift every potion of the family alike):')
for f, big in fam:
    print(' ', f, ', '.join(f'{n} {t:+.2f}' for t, n in big))
