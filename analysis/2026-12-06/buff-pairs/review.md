# Review: docs/architecture/9-data/buff-pairs.csv against the LoreRim potions

Reviewer: adversarial pass, 2026-12-06. Read-only. Scripts: `p1.py`..`p18.py` in this scratchpad.

Sources and how each was used:
- **D** = the item dump `Huginn_All.csv` (2026-10-10, v0.23.26): 317 potions, 397 food, 128 poisons (forms). Effect names, actor values, magnitudes and effect text are record data and trustworthy. `effectColumn` and `cap` are the catalog of that day (before the 0.24.27 population split and the November rework).
- **L** = the live v4 selection logs (`Huginn_Selections_v3-20261204-160433-1.jsonl`, `...-20261206-191946-1.jsonl`, `Huginn_Selections_v3.jsonl`; builds 0.24.42 to 0.24.59). Their `cap` lines give the current catalog's cap(i) for every potion the character carried. I took the majority value per form, because ids do not survive a log rotation.
- **B** = `configs/Huginn_Bootstrap.json`: 94 needs, 243 columns.
- **C** = the code (`NeedEvaluator.cpp`, `CandidateFilters.cpp`, `LiveValues.h`, `SpellPower.h`, `WeaponLoadout.h`, `NeedScope.h`).

"Inferred" marks anything that is not read directly from one of those.

The draft has 244 rows: 46 main, 49 edge, 149 anti.

---

## 0. The three findings that matter most

1. **The draft leaves alone the family weights that cause the reported problem.** B: `fortify_skill` gets combat_onset +0.84, boss_fight +0.85, **loadout_staff +0.97** and **magicka_burn +0.77**. `fortify_combat` gets in_combat +0.92. `fortify_vital` gets combat_onset +1.12 and boss_fight +1.11. Each potion carries its family column at the same value as its specific column. L shows this: Fortify Destruction (Good) has fortify_skill = fortify_skill_destruction = 1.0. So every family term still lifts every potion of the family alike, whatever the specific rows say.
   - A further contributor the draft keeps: enemy_far × fortify_skill_archery +0.98 and mounted × archery +1.00 lift Fortify Marksman for a mage whenever a hostile is far away.
   - L: Fortify Marksman was on a key in 14 combat contexts with sword + destruction in hand, and in 5 with destruction alone.
2. **Hybrid hands cancel the one-to-one.** L: 1,272 of 2,621 logged combat contexts (49%) have two hand needs on. These include one-handed + destruction (793), destruction + restoration (223), destruction + alteration (166) and destruction + conjuration (64).
   - With equal-sized main and anti weights, the draft nets **0** for the right potion in every one of these. Fortify Destruction with a sword in the other hand: +1 main, −1 anti from loadout_one_handed. Fortify One-Handed: +1, −1.
   - Every wrong potion nets −1 or −2, so their order is right, but the right potion loses all its lift against the outside option and the other items.
   - Shield + destruction: Fortify Block nets 0. Table in §4a.
3. **Hand-specific potions get edges that do not depend on the hand.** The note "rides on the main pair" is false for a linear sum: an edge adds whatever is in hand. That holds for 14 edge rows, for example:
   - boss_fight × Fortify Destruction lifts it while holding a bow.
   - sneaking × Fortify One-Handed lifts it for an archer.
   - physical_damage_rate and target_archer × Fortify Block lift it without a shield (θ +1.00 and +0.999 already).

   The same is true of the main loadout pairs themselves: loadout_* reads "equipped", not "in a fight". So a loadout_destruction main lifts Fortify Destruction in town as well. L shows this only mildly: 17 calm contexts.

Suggested direction (inferred design; not checked in code). Add a runtime cross-feature `skill_matches_hand`: 1 when an item's fortify-skill column matches a loadout in hand. It would sit beside `ammo_matches_launcher` and `school_fortified` (`core/CrossFeatures.h`). Then:
- pair combat_onset, boss_fight and in_combat with that feature;
- set the family × situation weights, and loadout_staff / magicka_burn × fortify_skill, to 0.

That gives AND gating and no hybrid cancellation, and replaces most of the 149 anti rows.

---

## 1. Potion effects in the load order (D, non-detrimental, kept rows)

"forms" counts distinct potion forms. "live cap" is the current catalog's cap from L, for potions the character carried.

| column | effect (archetype 34 = value modifier unless noted) | primaryAV | forms | example | Requiem / LoreRim effect text (D) | live cap (L) |
|---|---|---|---|---|---|---|
| fortify_skill_destruction | Fortify Destruction | Destruction | 4 | Potion of Fortify Destruction (Good) | "Destruction **skill** is 25 higher" | 0.45-1.0 |
| fortify_skill_destruction | Fortify Destruction (Welkynd Stone) | DestructionMod | 3 | Welkynd Stone | "Destruction spells **cost** 10% less" | 1.0 |
| fortify_skill_conjuration / restoration / alteration / illusion | same pair: skill +25 potion, plus Welkynd cost −10% | <School> / <School>Mod | 4 + 3 each | Potion of Fortify X (Good) | as above | 0.33-1.0 |
| fortify_skill_archery | Fortify Marksman | MarksmanPowerMod | 11 | Potion of Fortify Marksman | "Ranged weapons deal X% more damage" | 0.5-1.0 |
| fortify_skill_archery | Fortify Marksman Armor Penetration | MarksmanMod | 6 | Potion of Keenshot | "Armor penetration with ranged weapons +5" | (not carried) |
| fortify_skill_one_handed | Fortify One-Handed | OneHandedPowerMod | 14 | Skooma, White Phial | "One-handed weapons deal X% more damage" | 0.38-1.0 |
| fortify_skill_one_handed | Fortify One-Handed Armor Penetration | OneHandedMod | 6 | Potion of Conflict | "Armor penetration with one-handed weapons +5" | (not carried) |
| fortify_skill_two_handed | Fortify Two-Handed | TwoHandedPowerMod | 8 | Skooma, White Phial | "Two-handed weapons deal X% more damage" (no 2H armour-pen potion) | 1.0 (Skooma) |
| fortify_skill_block | Fortify Block | BlockPowerMod | 4 | Potion of Fortify Block | "Blocking absorbs 25% more damage **and bashing does more damage**" | 1.0 |
| fortify_skill_sneak | Fortify Sneak (archetype 5) | SneakPowerMod | 7 | Remiel's Invisibility Potion, White Phial | "20-50% harder to detect, movement noise halved" | 0.5-1.0 |
| fortify_skill_lockpicking | Fortify Lockpicking | LockpickingMod | 10 (6 are Larceny) | Potion of Larceny | "Lockpicking **expertise** +3..6" | 0.33-1.0 |
| fortify_skill_pickpocket | Fortify Pickpocket | PickPocketPowerMod | 10 (6 are Larceny) | Potion of Larceny | "60% more likely to succeed" | - |
| fortify_skill_speech | Fortify Speech | Speechcraft | 4 | Potion of Fortify Speech | "Speech skill 25 higher" | - |
| fortify_skill_speech | Fortify Barter | SpeechcraftPowerMod / SpeechcraftMod | 4 + 2 (bard songs) | Potion of Fortify Barter | "Prices 25% more favorable" | - |
| fortify_combat_unarmed | Fortify Unarmed | UnarmedDamage | 7 (3 Skooma) | Potion of Fortify Unarmed | "+15 unarmed damage" | 0.33-0.67 |
| fortify_combat_attack_damage | Increased Damage (scripted) | - | 10 | "Taunting Enemies" (Taunt Your Enemies.esp, value 0, OCF_Placeholder_Dummy) | "all damage **and spell duration** +10%" | - |
| fortify_vital_health | Fortify Health | Health | 13 | Potion of Fortify Health | "Health +100 for 300 s" | 0.36-0.74 |
| fortify_vital_health | **Fortify Spells** (Welkynd) | Health (!) | 3 | Welkynd Stone | "**Spells cost 10% less**". Mis-mapped, still in live L (0.2-0.33) | 0.33 |
| fortify_vital_health / magicka / stamina | Increase Health / Magicka / Stamina (script) | - | 1 each | Ashes of St. Sard (Vigilant) | permanent +10, a one-off item, not a fight buff | - |
| fortify_vital_magicka | Fortify Magicka | Magicka | 10 | Potion of Fortify Magicka | "+X Magicka for 300 s" | 0.17-1.0 |
| fortify_vital_stamina | Fortify Stamina | Stamina | 20 (7 are Plunder) | Potion of Plunder, Skooma | "+X Stamina" | 0.12-1.0 |
| regen_health | Fortify Health Regeneration / Healing Poultice | HealRateMult | 7 + 1 | Potion of Fortify Health Regeneration | "Health regenerates 200% faster" | 0.14-0.71 |
| regen_magicka | Fortify Magicka Regeneration / Regenerate Magicka | MagickaRateMult | 8 + 3 | Potion of Fortify Magicka Regeneration | "+100% / +25% faster" | 0.2-0.4 |
| regen_stamina | Fortify Stamina Regeneration / Spiritedness | StaminaRateMult | 7 + 3 | Potion of Fortify Stamina Regeneration | "+100% faster" | 0.5-1.0 |
| regen_stamina | "Slow" (Pyroil Tar) | StaminaRateMult | 1 | Pyroil Tar | weapon coating text: **mis-map** | - |
| movement_speed | Fortify Speed | SpeedMult | 4 | Potion of Fortify Speed | "Movement speed +15%" | 0.17-1.0 |
| movement_jump_fall | Fortify Jump | JumpingBonus | 4 | Potion of Fortify Jump | "Jump 200% higher **and immune to fall damage**" | 0.59 |
| movement_water_walking | Waterwalking | WaterWalking | 1 | Potion of Waterwalking (Dragonborn) | 120 s | - |
| utility_water_breathing | Waterbreathing | WaterBreathing | 4 | Potion of Waterbreathing | 300 s | 0.67 |
| utility_carry_weight | Fortify Carry Weight | CarryWeight | 12 (7 Plunder) | Potion of Plunder | "+50 for 600 s" | 0.75-1.0 |
| stealth_invisibility | Invisibility (archetype 11) | Invisibility | 14 | Potion of Escape | 20-60 s | 0.42-0.45 |
| defense_armor | Fortify Armor Rating | DamageResist | 4 | Potion of Fortify Armor Rating | "+150 armour for 120 s" | - |
| defense_armor | Dragon Infusion | script | 1 | Dragon Infusion | "10% less damage from dragons" | - |
| defense_reflect | Reflect Damage | ReflectDamage | 4 | Potion of Reflect Damage | "reflect 10% of melee damage" | 0.56-1.0 |
| resist_fire / frost / shock / magic / poison | Resist X | <X>Resist | 7 / 6 / 6 / 9 / 3 | Champion's Potion | 120 s | 0.12-1.0 |
| restore_* / cure_* | (not buffs; listed for completeness) | | 47 / 21 / 24; 12 | | | |
| survival_warmth | Restore Cold | Mood | 1 | Potion of Morwha's Grace | | |
| transform_werewolf | Beast Form | | 1 | Potion of Beastblood | | |

**Odd or wrong mappings among potions (D):**
- `utility_unlock` ← "Hidden Potential", 2 forms (Biggie Traits: pick an extra trait), routed by `desc` on the word "unlocks". Dangerous: lock_in_crosshair is scoped to utility_unlock, so these would rise at every lock.
- `restore_magicka` ← Varla Stone "Recharge Weapons" (keyword route; magnitude 1e9 = full restore). It would answer magicka_deficit; it should be soulgem_charge-like.
- `fortify_vital_health` ← Welkynd "Fortify Spells" (Health AV, text says spell cost). Confirmed still mapped in L.
- `meta_xp_gain` ← "Blessing of the Spring" (permanent +10% magic resist).
- `control_paralysis` ← "Acrobatics" (Forgotten City elixir).
- `regen_stamina` ← Pyroil Tar "Slow".
- `vision_light` ← Dwarven Drone Fly (summon; kept 0).

The unmapped scripted entries (camps, perk points, vampire / lycan progress, White Phial effect, Ghostveil) are correctly out.

**Absent from the load order as potions (D, by effect name, not by column):** Fortify Smithing, Enchanting, Alchemy, Heavy Armor, Light Armor; Night Eye; Detect Life; Muffle; weapon speed; power attack; critical; sneak attack; bash.

**Food (separate note).** Food carries the same columns (D):
- fortify_vital_health 101, regen_magicka 73, fortify_vital_stamina 54, fortify_vital_magicka 41, regen_health 28, utility_carry_weight 16, movement_speed 7;
- fortify_skill one-handed, two-handed and archery on 5 dumplings / brews; fortify_combat_unarmed 2; defense_armor 56 (Alcohol).

L shows the current caps are high for food: Beef Stew / Venison Stew / Meat Pie fortify_vital_health 1.0, Bread fortify_vital_stamina 0.86 and carry 1.0.

**Poisons:** "Remiel's Frenzy Poison" (HLIORemi.esp) carries Fortify One-Handed and Fortify Two-Handed at +10%, not detrimental. Probably a self-buff side effect of a frenzy poison. Minor.

---

## 2. Coverage gaps (potion columns with no row in buff-pairs.csv)

| column | potion forms | note |
|---|---|---|
| resist_fire / frost / shock / magic / poison | 31 | They have their own obvious pairs (fire_damage_rate, enemy_casting_*, ...), and the family `resist` has no weight over 0.25, so there is no family lift problem. The anti-correlation (Resist Fire while frost is incoming) is not in the draft. Optional. |
| defense_armor | 4 potions + 56 alcohol food | B: physical_damage_rate × defense_armor +0.83. No anti, no hand rows. |
| defense_reflect | 4 | No pair at all, even in B (physical_damage_rate × reflect 0.00). Wants enemy_close / physical_damage_rate. |
| utility_unlock (Hidden Potential) | 2 | A mis-map, not a gap. Fix the route (§1). |
| fortify_vital_* "Increase X" (Vigilant permanent stats) | 3 | Not a buff; would be lifted at combat_onset by the family. Better excluded or given its own column. |
| transform_werewolf, survival_warmth, meta_xp_gain, control_paralysis | 1 each | Out of scope; two are mis-maps. |

**Draft columns whose existing obvious pairs it does not list.** These are all in B at precision 1, so the CSV is not the whole picture of what moves each column:
- fortify_vital_magicka: magicka_deficit +1.45
- fortify_vital_health: health_deficit +0.41
- fortify_vital_stamina: stamina_deficit +0.50, fatigue +0.97, swimming +1.00
- utility_water_breathing: swimming +1.45
- fortify_skill_block: enemy_close +1.00
- stealth_muffle: sneak_detected +1.00
- regen_health: poisoned +1.07, drain_health +0.66, vampire_sun_exposure +1.00
- regen_magicka: drain_magicka +0.99
- regen_stamina: drain_stamina +1.00
- stealth_invisibility: enemy_count +0.87, target_archer +0.96, vampire_sun_exposure +1.00

Several of these are themselves one-to-one problems:
- enemy_close × Fortify Block fires with no shield.
- swimming × Fortify Stamina fires on every swim.

---

## 3. Dead rows

**Columns no potion carries (D): 63 rows.**
- fortify_combat_weapon_speed / power_attack / armor_penetration / crit / bash: 8 rows each.
- fortify_skill_smithing / enchanting / alchemy: 4 each.
- heavy_armor / light_armor: 2 each.
- sneak_attack 2, stealth_muffle 2, vision_night_eye 2, vision_detect_life 1.

Some still have carriers of other kinds:
- Crafting columns: only via apparel (alchemy 190 armour, smithing 2, enchanting 0 in D). Apparel already passes only the matching-bench hard gate (`no_workstation`), so the 6 wrong-bench antis and 3 in_combat antis duplicate a filter.
- muffle / night eye / detect life: spells, scrolls and staves only.
- armor_penetration: 95 armour items, and armour other than craft apparel is not a candidate (3-candidate-filtering.md §1).
- **fortify_combat_bash: no carrier of any kind.** Fortify Block's text includes bash damage, so the bash rows belong on fortify_skill_block.

**Rows on needs that always read 0 or have no bootstrap row: 5.**
- `sneak_detected` returns 0 ("deferred", NeedEvaluator.cpp:182). It is used by fortify_skill_illusion (edge), fortify_skill_sneak (edge) and **stealth_invisibility (main)**. Invisibility's main pair is dead. Its only live triggers are sneaking (+0.97, which wastes the potion), enemy_count, target_archer and vampire_sun_exposure.
- `target_stamina_low` returns 0 ("deferred, perception line", :114). Used by the fortify_combat_power_attack edge.
- `loadout_quarterstaff` is evaluated (NeedEvaluator.cpp:173) but is not among B's 94 needs. The draft already says so.

**Nearly dead:** fortify_combat_attack_damage. Its 10 potion carriers are the "Taunting Enemies" placeholders (value 0, never carried in D). Their effect also lengthens spell duration, so its 5 spell-hand antis are wrong for the only carrier.

---

## 4. Multi-effect potions

D: 25 of 317 potions carry two or more of the draft's columns. Food: 111 of 397.

| potions | columns | forms | what the draft does |
|---|---|---|---|
| **Welkynd Stone** (CC Curios; carried, 369 log rows) | all 5 fortify_skill_<school> (live cap **1.0 each**, all cost −10%), fortify_vital_magicka, regen_magicka, fortify_vital_health (mis-map), restore_magicka | 3 | One school in hand: +1 main −4 antis = **−3** on the school block. Two schools: −4. Cost reduction for every school is exactly what a mage wants. Worst case in the draft. |
| **Potion of Plunder** | utility_carry_weight + fortify_vital_stamina | 7 (58% of carry potions) | Encumbered out of combat: +carry main, but −downtime anti and −spell-hand antis on the stamina part. It sinks the main carry-weight potion exactly when it is wanted. |
| Potion of Larceny | lockpicking + pickpocket | 6 | No cross-antis. The pickpocket main (sneaking) lifts Larceny on every crouch in a dungeon: a misfire. |
| Skooma, Sweet Skooma, Skooma Pipe | 1H + 2H + unarmed + stamina + regen stamina (+ paralysis, damage health) | 3 | Any one hand: +1, −2 or more. Sinking a drug with self-harm is acceptable. |
| Remiel's Invisibility / Philter of Light Feet | stealth_invisibility + fortify_skill_sneak | 2 | Sneak's in_combat anti sinks an escape (invisibility) potion in combat. |
| The White Phial (Full) | archery + 1H + 2H (+50% each), magicka, stamina, sneak, resist magic, restore health | 1 | Any one weapon hand: +1 −2 = **−1**. The quest phial is good with any weapon. |
| Serana's Experimental Potion | all three fortify_vital and all three regen | 1 | Magicka parts' melee antis and stamina parts' spell antis always fire: roughly a wash. |
| Champion's Potion | fortify health + stamina, resists, restores | 1 | fine |
| Calm Animals Through Music (bard) | fortify health + magicka | 1 | noise |

**Beyond potions, the same rows hit other kinds (D):**
- 108 forms carry two or more hand-skill columns: 66 armour (33 with all five schools), 30 spells, 7 potions. The spells include "Aid" (Spell / Scroll / Staff of Aid: all 18 fortify_skill columns, an ally buff).
- 17 Muffle / Silent Steps / Muffling Sphere spells, scrolls and staves carry movement_speed ("Muffle (Improved): move 2% faster while sneaking"). The draft's anti movement_speed × sneaking sinks Muffle while sneaking, which is when it is cast.
- Food: 45 forms are fortify_vital_health + regen_magicka (crab legs, fish). regen_magicka's melee-hand antis push a warrior's meals down. 175 food forms carry fortify_vital_*, and the downtime anti hits all of them (§5).

---

## 4a. Hybrid hands

Net hand-row sign per loadout, with main and edge counted +1 and anti −1 (p14.py):

| column | sword + shield | sword + destr. | destr. + resto. | dual destr. | greatsword | bow | staff + destr. | shield + destr. | quarterstaff |
|---|---|---|---|---|---|---|---|---|---|
| fortify_skill_destruction | −1 | **0** | **0** | +1 | −1 | −1 | +1 | +1 | 0 |
| fortify_skill_restoration | −1 | −2 | **0** | −1 | −1 | −1 | −1 | −1 | 0 |
| fortify_skill_one_handed | +1 | **0** | −2 | −1 | −1 | −1 | −1 | −1 | 0 |
| fortify_skill_block | +1 | −1 | −2 | −1 | **−1** | −1 | −1 | **0** | 0 |
| fortify_vital_magicka | −1 | 0 | +2 | +1 | −1 | −1 | +1 | +1 | 0 |
| regen_magicka | −1 | 0 | +2 | +1 | −1 | −1 | +1 | +1 | 0 |
| fortify_skill_two_handed | −1 | −2 | −2 | −1 | +1 | −1 | −1 | −1 | **+1** |

Notes on the table:
- In L, half the combat contexts are hybrid. The user's character runs one-handed + destruction in 793 of 2,621.
- Weights are not ±1 in practice, but any anti weight close to the main's gives the same zero. An anti much smaller than the main (for example −0.3 against +1) keeps the order and keeps most of the lift. That is the cheap fix if the cross-feature is not built.
- Unarmed's anti list includes loadout_staff but not loadout_quarterstaff.

---

## 5. Invalidated pairs

| pair | verdict | evidence | suggested change |
|---|---|---|---|
| (missing) family rows: combat_onset / boss_fight / loadout_staff / magicka_burn × fortify_skill, in_combat × fortify_combat, combat_onset / boss_fight × fortify_vital | **missing** (the root cause) | B values in §0; L caps family = specific | Zero them, or move them onto a match-the-hand cross-feature |
| fortify_skill_* − other loadout_* (≈70 anti rows) | **misfire** on hybrids | §4a; L 49% hybrid combat contexts; Welkynd −3 | Small anti (e.g. ≤ 1/3 of main) or the cross-feature instead |
| fortify_skill_destruction + boss_fight; conjuration + combat_onset; restoration + ally_injured; illusion + enemy_count; one_handed + sneaking | **misfire** (not hand-gated) | Linear sum; 14 such edge rows | Drop, or put them on the cross-feature |
| fortify_skill_archery + enemy_far / mounted | **misfire** (keeps the reported bug) | B +0.98 / +1.00; L Marksman shown with sword + destruction 14×, destruction 5× | Keep only via a hand-matched feature. enemy_far × loadout_archery is already implied by the hand pair. |
| fortify_skill_archery − enemy_close | weak; fine | | keep |
| fortify_skill_block − loadout_two_handed | **wrong** (inferred) | Vanilla Block skill and BlockPowerMod apply to weapon blocking. Requiem keeps two-handed weapon blocking (inferred, not checked in records). | Drop. Keep the spell and bow antis. |
| fortify_skill_block + target_archer / physical_damage_rate / enemy_close (B) | **misfire** | Fires with no shield or two-hander (B 1.0 each) | Hand-gate |
| fortify_combat_bash + loadout_shield / enemy_close (8 rows) | **dead**; wrong column | No carrier of any kind; Block's text includes bash | Delete; enemy_close belongs on fortify_skill_block, gated |
| fortify_skill_two_handed + loadout_quarterstaff | **answer: yes, but misfire for the mage** | C: LoreRim quarterstaffs are kTwoHandAxe and use the TwoHanded skill (the Staff of Wandering Stars record), so TwoHandedPowerMod applies (inferred). The split was made because the user's mage carries one as a walking stick (4,706 contexts). | Keep only as a weak edge, or not at all; it also needs a B row |
| fortify_skill_heavy_armor / light_armor + physical_damage_rate, boss_fight | **dead** | No potion; 3 armour items + Aid | Delete; do not build a "wearing heavy armour" need for this |
| fortify_skill_smithing / enchanting / alchemy − other bench (6), − in_combat (3) | **redundant** | No potions; apparel is gated by `no_workstation` | Delete the antis; the mains are already 1.0 in B |
| fortify_skill_pickpocket + sneaking | **misfire** | Fires on every crouch. 6 of 10 pickpocket potions are Larceny, which also carries lockpicking. | Drop until a need exists; keep − in_combat |
| fortify_skill_sneak − in_combat | **misfire on multi-effect** | Sinks Remiel's invisibility potions (2) mid-fight | Keep but small, or exempt stealth_invisibility carriers |
| stealth_invisibility + sneak_detected (main) | **dead** | sneak_detected is always 0 | Implement the need or promote enemy_count / target_archer (B already ~0.9) as the main |
| stealth_invisibility + sneaking | **misfire** | Spends a 20-60 s potion on every crouch (B +0.97) | Lower; no in_combat anti (escape) |
| stealth_muffle + sneaking, − in_combat | fine but potion-dead | Spells, scrolls, staves only (84) | keep |
| movement_speed − sneaking | **wrong** | 17 Muffle / Silent Steps items carry movement_speed (a sneaking speed bonus) | Delete |
| movement_speed + encumbrance | **weak / wrong trigger** | An overencumbered player cannot run; +15% walk speed does not fix that (inferred). B family movement × downtime +0.39. | Gap: no travel / flee / slowed need. Leave unpaired rather than misfire. |
| movement_jump_fall + drop_ahead / falling | **right; gap rejected** | D: every Fortify Jump potion says "immune to fall damage", so it is a slow-fall item | keep; the "climbing" gap is low value |
| movement_water_walking − underwater | **mis-signed** (inferred) | Water walking cast underwater lifts the player to the surface (vanilla behaviour): an escape from drowning | Drop, or make it + |
| utility_water_breathing + underwater / deep_water_ahead | fine | B already +1.0 / +1.97; swimming +1.45 exists | keep |
| utility_carry_weight − in_combat | fine | | keep. The conflict is Plunder's stamina part (below). |
| fortify_vital_* − downtime (3 rows) | **mis-signed** | B: downtime × fortify_vital_health +0.106 (precision 18), magicka +0.138 (13), family +0.188 (20). Precision above the prior 11 means the fit saw it. 175 food forms (meals eaten in downtime) and 7 Plunder potions carry the column. | Delete |
| fortify_vital_health + boss_fight (main), + enemy_count | weak main | Fortify Health raises current health too (vanilla), so health_deficit (+0.41, B) / health_falling is the truer main | Make health_deficit / health_falling the main |
| fortify_vital_magicka edges loadout_<school>; − melee hands | OK, but cancels on spellsword | §4a | small antis |
| fortify_vital_stamina − spell hands | **weak / wrong** for LoreRim (inferred) | Sprint, dodge ("Decrease Dodge Cost" exists in D) and swimming use stamina for a mage; Plunder carries it | Drop the spell antis |
| fortify_vital_stamina + loadout_shield | OK (inferred: block costs stamina) | | keep |
| regen_health − restore_pending_health | **mis-signed per B** | B +1.17 at precision 1: restore_pending is only > 0 while hurt (confounded with health_deficit) | Keep the anti only if it is smaller than the health_deficit main; otherwise it nets nothing |
| regen_magicka / regen_stamina − restore_pending_* | same | B +0.99 / +0.985 | same |
| regen_health + regen_suppressed | right sign | Suppression lowers HealRateMult; +200% offsets it. B family +0.25. | keep |
| regen_health − health_falling | right | LoreRim natural regen is slow (needs.csv combat_regen_ok note) | keep; consider − in_combat |
| regen_* missing: poisoned, drain_<vital> | **missing** (already in B at about 1.0) | needs.csv obvious_effects | list them |
| regen_magicka − melee hands | **misfire on food** | 45 + 11 regen_magicka foods | small or none |
| fortify_combat_unarmed + hands_empty; − loadout_* | right direction | In L, Fortify Unarmed was on a key in 5 of 39 combat contexts with a quarterstaff. The anti list lacks loadout_quarterstaff. | Add − loadout_quarterstaff. The in_combat × fortify_combat family +0.92 must go or the antis must outweigh it. |
| fortify_combat_sneak_attack − in_combat | mislabeled ("a hand that cannot use it") | 0 potions, 2 gloves | harmless |
| vision_night_eye − in_combat | **wrong** | A dark fight wants it; spells only | Drop (answers the draft's QUESTION) |
| vision_detect_life + sneaking | weak | Spells only | keep or drop; not potion-relevant |
| fortify_skill_speech + merchant_in_crosshair | right; covers both Barter (prices) and Speech (+25 skill) | D | keep |
| fortify_skill_lockpicking + lock_in_crosshair | right | Requiem "expertise": locks above it are harder (inferred from text). The need is scoped. | keep |
| fortify_skill_<school> + magicka_burn (absent; B family +0.77) | **split semantics** | One column holds a skill potion (skill +25) and the Welkynd cost −10% (XxxMod) | magicka_burn fits only the cost effect. The column cannot tell them apart: zero the family weight. |

---

## 6. Requiem / LoreRim semantics found

- **Fortify <School> potions** raise the **skill AV by 25** (D text: "Destruction skill is 25 higher"). Vanilla's potions use the power modifier ("spells X% stronger"); these do not.
  - C (SpellPower.h): "Requiem scales magnitude and duration with [skill and perks]". So the potion raises magnitude / duration through Requiem's perk entry points.
  - Whether skill also lowers cost depends on the cost GMSTs (fMagicCasterSkillCost*). I believe Requiem removed skill-based cost reduction, but that is **unverified**: check the GMSTs in Requiem.esp, or a spell's `hg cap` cost before and after a potion.
  - The cost effect in this load order is the Welkynd Stone's `<School>Mod` ("cost 10% less").
  - So magicka_burn pairs with the Welkynd effect (and cost apparel), not with the potions.
- **Staves:** C (LiveValues.h) holds staves at record numbers: "no caster skill". So a Fortify <School> potion does not strengthen a staff (inferred from the project's own model, not checked in game). B's loadout_staff × fortify_skill +0.97 is a misfire that lifts every fortify-skill potion, Lockpicking included, while a staff is in hand.
- **Marksman / One-Handed / Two-Handed:** each splits into damage % (PowerMod) and armour penetration (Mod). Two-Handed has only the damage potion. Both potions map to the same fortify_skill_* column. The catalog does not use fortify_combat_armor_penetration for potions, which suits hand matching.
- **Block:** BlockPowerMod. Absorbs more and increases bash damage.
- **Heavy / Light Armor:** no potions exist.
- **Sneak:** detection −20..50% and noise halved, like Muffle.
- **Lockpicking:** "expertise +3..6".
- **Pickpocket:** success +60%.
- **Speech vs Barter:** both exist and both map to fortify_skill_speech. Barter = prices (SpeechcraftPowerMod); Speech = skill +25.
- **Jump:** includes fall immunity.
- **Speed:** +15%.
- **Quarterstaff:** kTwoHandAxe, TwoHanded skill (C, WeaponLoadout.h; record of the Staff of Wandering Stars). So Fortify Two-Handed applies (inferred from the engine using the weapon's skill).
- **Survival:** regen_suppressed reflects LoreRim hunger, thirst and fatigue stages lowering the regeneration actor values (needs.csv).

---

## 7. Gaps

| gap | verdict |
|---|---|
| no need for armour type worn | **Confirmed but moot.** No Fortify Heavy / Light Armor potion exists; 3 armour items. Not worth a need. |
| no pickpocket target need | **Confirmed.** A non-hostile NPC in the crosshair while sneaking (the crosshair ref is already read for merchant_in_crosshair). Until then, drop the sneaking main. |
| no travelling need | **Confirmed, low value.** Speed potions are 4, plus 7 foods. A flee need (health_falling + enemies) or a "player slowed" need (control_slow on the player) would serve speed better. |
| no ledge-to-climb need | **Rejected.** Fortify Jump is a fall-immunity potion, served by drop_ahead / falling. |
| **new:** no "this buff already running" signal | No active-buff filter exists for Fortify skill / vital / regen / carry / speed items (CandidateFilters.cpp item arm: only resist, waterbreathing, invisibility). After drinking Fortify Destruction the next one still ranks. Fix with a filter or a `school_fortified`-style feature. |
| **new:** sneak_detected not implemented | 3 draft rows dead (§3) |
| **new:** no combat gate on hand pairs | loadout_* is "equipped", so mains lift potions out of combat. Needs an interaction (cross-feature) or the family's combat terms. |
| **new:** no "spell cost matters" signal distinct from magicka_burn | Only relevant to Welkynd and cost apparel |
| **new:** follower-targeted buffs (Aid) | Carry every fortify_skill column; the hand antis are meaningless for them (an ally gate already filters them) |

---

## 8. Needs a fresh dump?

**Yes.**
1. **The dump's cap is obsolete.**
   - Fortify Destruction (Good): 0.034 in D, 1.0 in L.
   - Fortify Marksman (Good): 0.059 in D, 1.0 in L.
   - Welkynd school columns: 0.034 in D, 1.0 in L.

   D was written before the 0.24.27 timed / constant population split. Any magnitude reasoning, and any refit check of the draft, needs current caps. L covers only what the character carries.
2. **Mappings to re-check in a fresh `hg dump all`:**
   - Hidden Potential → utility_unlock (interacts with the scoped lock need);
   - Varla Stone → restore_magicka;
   - Blessing of the Spring → meta_xp_gain;
   - Acrobatics → control_paralysis;
   - Pyroil Tar → regen_stamina;
   - Muffle (Improved) → movement_speed;
   - armour-penetration potions → fortify_skill_*;
   - the crafting apparel counts (smithing 2 and enchanting 0 look low for LoreRim);
   - the "Taunting Enemies" placeholders.

   Welkynd "Fortify Spells" → fortify_vital_health is confirmed current from L, so no dump is needed for that one.
3. LoreRim has updated since 2026-10-10 (memory notes), so the potion list itself may have shifted.

The effect names, actor values and texts in §1 and §6 are record data and do not need a new dump.
