# Coverage audit: held items vs needs and effects (2026-10-10)

Offline, read-only. Proposals are in `proposed-pairs.csv`; none is applied.
(Written by the coverage agent; saved by the main session because the agent
could not write report files. Not yet verified.)

## Sources
- **v3 log:** `traces/2026-10-10/selections-v3-after-trace-04.jsonl`, read with `iter_v3`. 4,328 LoreRim decisions (one character, 11 launches, builds 0.23.15 to 0.23.26), 3,920 contexts, 238 forms: 226 held, 104 picked. The 7 Simonrim records are excluded. Strengths below are its in-game caps.
- **LoreRim dump:** `Documents\My Games\Skyrim.INI\SKSE\Huginn_All.csv`, 2026-10-07. Older format, with no payload, school or effect-conditions columns. 228 of 238 forms are in it, with no name mismatches.
- **Host mapper:** `build\tests\Debug\huginn_effect_report.exe`, built Oct 10 after the last mapper commit. Coverage 99.07%; output in `work\mgef.csv`, `work\caps.csv` and `work\unmapped.csv`.
- **Intermediate tables:** `work\held_joined.csv` (per item: cap, effect rows, routes), `held_pairs.csv`, `held_effects.txt`, `grading_low.csv`, `need_lift_at_picks.csv`, `tome_spells.csv`. The scripts are in `scripts\`.
- **Caveat:** marked *(inference)* = my reading, not data.

## 1. Held inventory (by picks)

| Item | Kind | Picks | Columns (strength) |
|---|---|---|---|
| Staff of Wandering Stars | quarterstaff | 123 | `weapon_type_warhammer`, `weapon_damage` 0.083 |
| Healing | spell, concentration | 63 | restore_health 0.099, restore_stamina 0.044 (hidden "Respite") |
| Ice Spike | spell | 40 | damage_health_frost 0.378, control_paralysis 0.197 (hidden "Deep Freeze"), stagger 0.142, slow 0.005 |
| Conjure Skeletal Hero / Soldier / Spirit Wolf / Avenging Wraith | spell | 35/27/26/19 | summon_creature 0.339 (all the same) |
| Arcane Anchor | not in catalog | 33 | transient; mis-credited menu picks (known bug) |
| Oakflesh on Self | spell | 28 | defense_armor 0.112 |
| Waterskin | food | 26 | survival_thirst 1 |
| Absorb Health | spell, concentration | 24 | absorb_health 0.011 |
| Sparks / Staff of Sparks / Battlestaff | spell / staff | 14/11/2 | damage_health_shock 0.044 |
| Circle of Strength | ground circle | 14 | absorb_stamina 0.006, ground_area |
| Fury | spell | 8 | influence_frenzy 0.258 |
| Muffle | spell | 7 | stealth_muffle 0.502, movement_speed 0.152 (hidden "Improved") |
| Transmutate Stride | spell | 6 | movement_speed 0.886 |
| Feather on Self | spell | 5 | utility_carry_weight 0.0046 |

Also held: about 60 foods, the College of Winterhold set, backpacks, circlets and robes, 8 soul gem stacks and 8 poisons. The player holds no torch, silver weapon, pickaxe, slow-fall item or crafting buff.

## 2. Orphans

**Columns with no pair of their own and none on their family:**
- **absorb_health** (Absorb Health, 24 picks) and **absorb_stamina** (Circle of Strength, 14). The absorb family has no pair; Absorb Health reaches only enemy_far (through aimed delivery) and mounted.
- control_stagger (43) and control_slow (40): secondary rows on bolts.
- movement_speed (Transmutate Stride, Muffle, speed potions).
- influence_frenzy (Fury, 8).
- control_silence: only Dispel Magic carries it, and that is a misroute.
- ground_area (Circle of Strength).
- Expected: resist_disease (roadmap disease_exposure) and self_harm_* (side effects).

**Need side:** magicka_deficit's prose lists "staff / weapon", but effects.csv pairs only kind_staff. The quarterstaff is kind_weapon (deficit 0.55 at its picks against 0.33 overall).

**Items with effects that map to no column:**
- Ocato's Recital: unmapped metamagic.
- College of Winterhold Gloves: the spell-power rule, so no column by design.
- Orcish Arrow of Shock: its enchantment is on the projectile's explosion, which the reader does not follow.
- Plain rings, Mystic Tuning Gloves and the Steel Elven hood have no effects, which is correct.

## 3. Dead needs

- target_daedra, target_werebeast (silver): no silver held.
- target_summoned: banish only, graded ~0.01.
- target_construct, target_spectral, target_monster: no pairs at all.
- drop_ahead: no slow-fall item held.
- workstation_smithing / enchanting / alchemy: no crafting gear.
- ore_vein: no pickaxe.
- darkness through a torch: no torch held.
- target_undead through sun damage or silver: no such item.
- loadout_restoration through Fortify Restoration: no such item.

All of these are expected for what is owned, apart from the three unpairable target families.

## 4. Suspicious mappings

1. **Quarterstaff typed as warhammer.**
   - It has both the WeapTypeWarhammer and WeapTypeQuarterstaff / WeapTypeQtrStaff keywords.
   - The load order has 959 such weapons; `weapon_damage` is graded against warhammers.
   - The two-handed typing drives `loadout_two_handed` (0.43 of contexts).
   - Other sub-types sit inside vanilla types the same way: halberd 519, pike 513, spear 456, katana 409, rapier 335, claw 353, whip 393, javelin 316.
2. **Dispel Magic (MGEF 6600C0A9) → control_silence = 1.** Routed by the Nox_KW_Illusion_Silence keyword; its description says "Dispels all magical effects".
3. **Potion of Dispel (87AD3A55) → cure_disease.** Archetype CureDisease, but the description says "All temporary effects are dispelled".
4. **The "transmut" name rule.** It catches Transmutate Fins (swim speed), Transmutate Strength (+attack damage) and Transmutate Adventure Gear.
5. **Nox_KW family tags.** They misroute Thoughtsteal, Race Against Time, Mind Vision, Reveal Secrets, Gather Shadows, Aura: Might and Nightmare 8702394E. The Requiem Illusion families are fine.
6. **Perk-gated hidden rows counted as the item's own:** Respite, Deep Freeze, the "(Improved)" rows, the Conjure "Potent" variants and Improved Mage Armor. *(Inference: these are perk conditions; the dump lacks a conditions column to confirm.)*
7. **Correct mappings:** Wines → defense_armor matches Requiem's alcohol *(inference)*; Hunting Bow of Draining and the Aversion axe match their records.
8. **Skeever meat** carries hidden 30 s restore rows, probably conditional.

**4a. Grading** (full list in `work\grading_low.csv`):
- **Concentration graded per second:** Absorb Health 0.011, Sparks and both shock staves 0.044, Healing 0.099, Healing Hands 0.124.
- **Wrapper duration ignored:** Circle of Strength steals 4/s for 30 s but is graded as 4 (0.006).
- **Timed Level effect against constant gear (mag × dur / 3600):** Feather 0.0046, Oakflesh 0.112, Charming Aura 0.107, Fortify Destruction potion 0.015, Fortify Conjuration potion 0.018, Fortify Block potion 0.042, Fortify Marksman potions 0.03 / 0.06, Fortify One-Handed potion 0.06, Resist Frost potions 0.08-0.13, Fortify Magicka potions 0.13 / 0.16.
- **Duration factor on instant effects:** Ice Spike control_slow 0.005; later Banish Daedra 0.006 and Expel Daedra 0.013.
- **Summons:** all 0.339, whatever the creature.

The absorb_health population is 781 items, 720 of them per-hit weapon enchantments. These estimates come from `scripts\pops.py`, which reproduces the in-game values to within about 0.01. With a 3 s channel, Absorb Health would rank ~0.55, Sparks ~0.40 and Healing ~0.31; Circle of Strength counted over its 30 s would rank ~0.99. These show sensitivity, not a recommended constant.

## 5. Likely next spells *(inference: tome list by magicka cost; Arcaneum not cached)*
- **Destruction:** Firebolt / Lightning Bolt (90), runes (180), Fireball / Chain Lightning (240), cloaks (320), Icy Spear / Thunderbolt / Incinerate (330). Covered through the damage family.
- **Conjuration:** Soul Trap (100), bound weapons (100-200), Banish (200), Command / Expel Daedra (300), Reanimate (400), atronachs (600-800). Gaps: soul_trap and influence_command are unpaired; banish is graded ~0.01.
- **Alteration:** Detect Life (50), Magelight (100), Stoneflesh / Ironflesh / Ebonyflesh, Featherfall (150), Paralyze, Waterwalking (200), Telekinetic Hand. Gaps: detect_life, water_walking, telekinesis and clairvoyance are unpaired; the Transmutate spells are misrouted.
- **Across all tome spells**, unpaired columns by count: control_stagger 198, control_slow 47, absorb_health 33, weakness_armor 19, movement_speed 18, utility_teleport 16, influence_command 13.

## 6. Patches: see `proposed-pairs.csv`
- **Obvious pairs:** P1-P12.
- **Obvious rules:** R1 quarterstaff column, R3 Dispel Magic override, R4 "transmut" rule, R5 wrapper payload × duration, R8 banish without the duration factor.
- **Needs data:** R2, R6, R7, R9-R11, G1-G3, D1-D8.
- **Next step:** a fresh `hg dump all`, then re-run the report tool to confirm R5 and R9.
