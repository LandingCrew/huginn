# Whole-load-order dump audit (2026-10-10)

Written by the dump-audit agent and saved by the main session; the agent could not write report files itself. Not yet verified. Findings table: `findings.csv`; scripts in `scripts\`, tables in `work\`.

## Method
- **Input:** `Huginn_All-20261010-2116.csv` (v0.23.26): 33,367 forms, 81,665 rows.
- **In scope:** Weapon 10,110, staves 2,518, Armor 8,577, Scroll 1,173, Spell 1,061, Food 397, Potion 317, Ammo 169, Poison 128, SoulGem 39, Light 5.
- **What was read:** the game's own effectColumn, effectRoute, effectKept and per-form cap. huginn_effect_report.exe was not needed.
- **Payload rows:** a payload counts when its wrapper row is kept and its route is not helper or unmapped (EffectMapper.cpp:608-635). The dump shows a payload's raw class. Zero-magnitude payloads were excluded from sections 4–5, because their final class is not in the dump.
- **Pairs:** from effects.csv `obvious_needs`. A need is answerable when any in-scope cap carries a paired column, family columns included.
- **Section 3:** a Python port of the KwTable / NameTable / StrongName / DescTable first-match logic, parsed from EffectRules.cpp, plus a port of DescSpec for disagreements. That port is noisy, so every group below was checked by hand against effectText.
- **Section 4 gates:**
  - Counted: HasPerk==1, GetRandomPercent, ActorType/IsUndead/GetIsRace==1, set or equipment checks, situational checks.
  - Treated as benign: Survival_ModeEnabled, EffectWasDualCast()==0, IsBlocking()==0, and `==0` immunity checks.
  - Target gates on columns that already name the target (turn undead, banish, sun) are excluded.
  - "Inflated" compares raw values (a port of RuleOf/MakeRow), not re-run percentiles.

## 1. Coverage (`work\coverage_by_column.csv`)

**Orphan specifics** (no pair on themselves or their family):

| column | forms | split by kind |
|---|---|---|
| control_stagger | 1,448 | Staff 588, Weapon 400, Scroll 257, Spell 200 |
| control_slow | 1,123 | Weapon 855 |
| soul_trap | 831 | Weapon 798 |
| absorb_health | 798 | Weapon 656, Spell 35 |
| absorb_stamina | 674 | Weapon 642 |
| movement_speed | 113 | |
| defense_reflect | 111 | Armor 99 |
| weakness_armor | 82 | |
| influence_frenzy | 72 | |
| influence_command | 57 | |
| drain_vital_health | 49 | |
| resist_disease | 49 | expected |
| weakness_magic | 42 | |
| control_silence | 38 | |

- **Reach through the family:** damage_health_frost/shock/magic/poison (1,492 / 1,447 / 919 / 240) and summon_creature (1,035) have no pair of their own, but reach needs through the family max.
- **Never carried:** defense_resist_power_attack, defense_resist_stagger, fortify_combat_bash, weaken_combat_weapon_speed, cure_paralysis, cure_injury, survival_fatigue, transform_vampire_lord, meta_potion_duration.

## 2. Unmapped (`work\unmapped_mgefs.csv`)
- **Rate:** 261 of 26,088 visible rows are unmapped (233 unmapped, 28 wrappers with nothing to read), on 251 forms. Visible helper rows: 17. Forms with effect rows but no effect column: 195.
- **By archetype:** Script 201, Cloak 25, ValueModifier 13.
- **By MGEF plugin:** Apocalypse 68, Triumvirate 54, Skyrim 25, Update 15, Vigilant 15, Requiem 13.
- **By winning plugin:** LoreRim Staves and Wands Patch 55, Scroll Patch 29.
- **Correctly ignored:** Raise Wall, Deep Storage, Spell Twine, Ocato's Recital, Druidcraft, Goodberry, Polymorph, camp builders, exchanger scrolls, karma and perk potions, Dispel Soul Gems.
- **Real gaps, about 25 forms:** Meridia's Retribution (000FEE38, 5, undead), Resist Freezing Water (01002EE9, 9), Daedric Crescent, Devastate, Soul Gem Evocation (872819C3), Konahrik's Privilege, Focused Mind, Telekinetic Execution. **Fix:** the per-load-order override file.
- **Design gap, about 20 forms:** spell power ("X spells do 25% more": Augmented Flames/Frost/Shock, the Clutch rings, College Gloves, Ahzidal, Jhunal, Modify scrolls).
- The Requiem, Odin and Vokrii archetypes are not in the unmapped tail; their issues are misroutes and conditions.

## 3. Misroutes at scale

| rule | forms | examples | correct column |
|---|---|---|---|
| StrongName "turn undead" over a Health VM (8717D82B, det=0, undead gate) | 589 | Imperial Sword of Rebuke / of Dismissal; text "deals 20 magic damage to undead" | damage_health_magic plus a bane; without StrongName it falls to restore_health |
| "(Improved)" perk rows routed by base name or keyword (598 rows, 78 MGEFs, 375 with HasPerk) | 554 | Fear (Improved) "lose 80 armor" → fear (48); Frenzy (Improved) "+16% phys dmg" → frenzy (43); Noise (Improved) "drain 40 magicka" → muffle (16) | drop as perk-conditional |
| Nox/WB keywords on script effects (23 MGEFs) | ~98 | ShadowStride: Mind Vision, Race Against Time, Reveal Secrets → invisibility; RestoreHealth: Visions: Healing, Aura: Thorns, King's Heart → restore_health; Illusion_Silence: Thoughtsteal, Dispel Magic → silence; also Consecrate Dead and Sunlight Targe → sun damage, Aura: Might → fortify_vital_health, Nightmare → fear, Possession → frenzy | the description wins over the family keyword |
| 000F52AB ash-pile helper (MagicSummonUndead, ReanimateAshPile, GetDead()==1) | 58 | Reanimate staves 48, spells 5, scrolls 5 → summon_creature | helper |
| name `mark\b` → teleport | 20 | Stave of Ferocity Mark, Holy Fire Mark, Atronach Mark | |
| name `transmut` | 9 | Transmutate Fins (swim speed), Transmutate Strength (+attack) | |
| name `disintegrat` | 8 | 8D005B40 / 8D000810 "reducing physical damage 6%" | weaken_combat_attack_damage |
| name `knock` / desc `unlock` | 8 | Wind Knockup; Sealed Resolve | |
| CureDisease archetype for Dispel | 2 | 87AD3A55 | |
| Varla Stone "Recharge Weapons" → restore_magicka at 1e9, read as full_restore | 1 | | weapon recharge |

**Gated rather than misrouted:** the Banish fallback damage rows (8719DC30 on 270 forms, plus 45 more) and the stagger fallback of the paralysis proc (8D0060ED, 390) are covered in section 4.

## 4. Conditions and scripts (`work\conditional_inflation_final.csv`)

**Kept rows:** 30,855, of which 9,182 are gated, on 5,235 forms. **Inflated forms:** 3,924 (3,088 presence, 846 magnitude). With every gate counted, 2,248 forms get every specific column from gated rows.

| gate | forms | top examples |
|---|---|---|
| bane target on a generic column | 1,371 | Shock Damage 8719DC31, 70 vs 35, on 776 weapons; Banish damage 270 + 29; Turn Stagger 78; Banish stagger 51 |
| caster perk | 1,329 | Impact 000153D3 on 422 items; Deep Freeze 151; Paralyzing Poison 87; Entropic Disarray 63; Electrostatic Discharge about 150 |
| random | 819 | Paralyze 5% on 391 weapons (0.219 vs spell 0.238); chaos 50% ×3 on 311 |
| situational | 396 | Nutrition, out of combat, on 229 foods; Moonfire 18 |
| set / equip | 34 | Deathbrand Boots |

**Columns created only by gated rows:** control_stagger 1,263, control_paralysis 693, damage_health_magic 414, fire 369, frost 343, shock 343, restore_stamina 331, damage_magicka 216.

**Scripts:** 2,560 kept script rows; 1,204 are graded with a magnitude above 0.
- 1,063 forms carry the frost Slow script (Nox_Destruction_Weakness): magnitude 50 on weapons, 5 on spells, unit unknown.
- 188 forms are graded at neutral 0.5 because the magnitude is 0.
- 12 have a placeholder magnitude of 1.
- 18 state a different number in their text.

## 5. Payloads
- **Population:** 465 forms carry wrapper rows; the 609 not kept are madAbsorb helper cloaks, which is correct. 137 forms keep a wrapper (271 payload rows: cloak 157, hazard 114). None uses the description fallback.
- **The wrapper's duration is never read:** median wrapper 30 s, median payload 1 s. 113 of 137 forms grade a tick of 1 s or less under a wrapper of 10 s or more.
- **Examples:** Thundering Hooves, 30 × 300–600 s, is graded as 30. Poison Shroud: 10/s × 60–120 s. Mara's Wrath: 30/s × 75 s.

| column | payload median | column median |
|---|---|---|
| damage_health_magic | 0.092 | 0.587 |
| damage_health_fire | 0.269 | 0.584 |
| absorb_health | 0.100 | 0.553 |
| absorb_stamina | 0.006 | 0.595 |
| influence_turn_undead | 0.002 | 0.485 |

## 6. Weapon sub-types (`work\weapon_subtypes.csv`)

5,116 of 10,110 weapons:

| sub-type | n | lands in |
|---|---|---|
| quarterstaff | 963 | warhammer 811, battleaxe 146 |
| shortsword | 583 | sword |
| halberd | 521 | battleaxe |
| pike | 519 | greatsword |
| spear | 458 | sword |
| katana | 457 | sword 417, greatsword 39 |
| whip | 393 | mace |
| claw | 358 | dagger |
| rapier | 335 | sword |
| javelin | 316 | sword |
| club | 126 | mace 91, warhammer 32 |
| scimitar / saber | 40 | |

**Effect on weapon_damage:** quarterstaff damage 114 vs warhammer 144 gives weapon_damage 0.40; javelin 54 vs sword 66 gives 0.35.

## 7. Grading, worst 10 (`work\grading_by_column_kind.csv`)

| # | columns | what goes wrong |
|---|---|---|
| 1 | fortify_skill_<school> | Armor is 96% of forms; potions 0.035, spells 0.01 |
| 2 | fortify combat skills | potions 0.04–0.12 against Armor 0.64–0.74 |
| 3 | resist_* | spells and scrolls 0.008–0.017, potions 0.09–0.13, Armor 0.60–0.65 |
| 4 | fortify_vital_* | spells 0.006–0.037 |
| 5 | utility_carry_weight | spells 0.009 |
| 6 | regen_* | potions 0.014–0.195 |
| 7 | damage_health_shock | bane-inflated; shock spells 0.40 vs fire 0.77 / frost 0.78 |
| 8 | influence_turn_undead / influence_banish | weapons 87–88%; spells 0.013–0.019 |
| 9 | damage_magicka / damage_stamina | weapons 74–84%; spells 0.06–0.09 |
| 10 | control_stagger / slow / paralysis | stagger: spells 0.14 vs weapons 0.79; slow below 0.13 for every kind; 5% procs grade like the Paralyze spell |

**Also:** concentration is graded per second (fire/frost 0.36–0.38 vs 0.77–0.78; restore_health 0.12 vs 0.43).

**Fix order:** C1–C3, M1 and P1 first. Then R6 can learn strength × timing_constant, or Level populations can be grouped by timing. Doc 11 declined regrading within each kind.

## 8. Needs (`work\needs_answerable.csv`)
- **No pair at all:** target_construct, target_monster, target_spectral; deliberate (doc 9:241).
- **Paired column carried by nothing:** fatigue × survival_fatigue. Fatigue is still reached through stamina items (669 forms).
- **Runtime only, by design:** ammo_matches_launcher, overshoot_*.
- **Thin, real scarcity:**

  | need | forms |
  |---|---|
  | workstation_enchanting | 4 |
  | workstation_smithing | 6 |
  | ore_vein_in_crosshair | 7 |
  | diseased | 20 |
  | drop_ahead | 37 |
  | deep_water_ahead | 38 |
  | darkness | 73 (5 torches) |
  | target_daedra / werebeast | 199 (silver) |

## Caveats
- Gate parsing is regex-based and reads OR clauses loosely.
- Form counts include the scroll, staff and wand copies of each spell (about 4 per Apocalypse MGEF).
- `work\misroute_groups.csv` is raw and full of false positives; do not quote it.
- The prior per-character audit's findings (quarterstaff, absorb, Feather, wrapper, concentration) are confirmed here at load-order scale, not redone.
