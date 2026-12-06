# Verification of the coverage audit (2026-10-10)

Read-only check at eecd5ed. Re-ran nothing that builds; my own scripts read the v3 log (iter_v3) and the Oct 7 dump.

**Context the report skips:** no code reads the obvious pairs yet (tests/core/ObviousPairsTests.cpp:4). The pairs are R6 priors, so no orphan changes scoring today.

1. **Absorb orphan: CONFIRMED.** In effects.csv, the absorb family, absorb_health and absorb_stamina have empty obvious_needs. absorb_magicka has only target_magicka_low. Absorb Health's other columns reach only enemy_far (delivery_aimed) and mounted (kind_spell). Circle also reaches boss_fight through timing_over_time (not mentioned).

2. **Quarterstaff: CONFIRMED in substance, partly WRONG in detail.**
   - The dump row has WeapTypeWarhammer, WeapTypeQtrStaff, WeapTypeQuarterstaff and OCF_WeapTypeQuarterstaff2H.
   - EffectMapper.cpp:145 does not depend on keyword order. It tests for WeapTypeWarhammer; anything else of type 6 becomes battleaxe. Of the 959 playable quarterstaffs, 813 type as warhammer and **146 as battleaxe**, so "959 such weapons" share type 6, not the warhammer column.
   - weapon_damage is grouped by the type column (:798-802), so it is graded against warhammers. Confirmed.
   - **WRONG:** "drives loadout_two_handed". That need is an equipped-slot fact (needs.csv:81), and the staff really is two-handed. R1 would not change it.
   - A new column breaks static_assert(243), the golden synthetic_v3.jsonl and the pair count. The effect fixtures have 0 quarterstaff rows.
   - **123 vs 74:** 123 is every key, wheel or menu decision that chose the staff (94/27/2), not held-row events. It includes 11 repeats and 27 picks out of combat. Doc 11's 74 is in-combat picks at the 16:42 snapshot; the full log has 96 in combat.

3. **magicka_deficit: CONFIRMED.** needs.csv:3 says "staff / weapon", while effects.csv pairs only kind_staff.

4. **Misroutes: CONFIRMED (6 spot-checked in the dump).**
   - Dispel Magic: Nox_KW_Illusion_Silence matches EffectRules.cpp:216, but the description says "Dispels all magical effects".
   - Potion of Dispel: archetype 3, "All temporary effects are dispelled".
   - Transmutate Fins and Strength: name route, matching the `transmut` rule at :299.
   - Thoughtsteal, Nightmare, Aura: Might: all keyword-routed, as claimed.

5. **Grading: mostly CONFIRMED; banish WRONG.**
   - Amount is mag × max(dur,1) (:512). Concentration spells have dur 0/1, so they are graded per second. effects.csv states this as the design.
   - The wrapper path uses the payload row alone (:620-631). Circle's 4/s × 30 s is on the wrapper record. The payload's own fields are not in this dump, so 0.006 = "4" is inference.
   - Timed Level (:515) and summons as D only are confirmed. Doc 11 already covers Feather, Oakflesh, Circle 0.006, Absorb 0.011 and summons not reading creature strength. New: the concentration and wrapper causes.
   - **Banish: WRONG.** Banish Daedra is mag 8, **dur 0**, so D = 1 (:92). 0.0064 is the magnitude percentile: 8 is the lowest of 394 banish rows, most of them weapons at 20-30. R8 (drop D) changes nothing.

6. **Dead needs: CONFIRMED but by design.** Doc 9:241 and the needs.csv notes say construct, monster and spectral have no obvious pairing, and to "leave it to theta". D6 contradicts that decision.

7. **Proposals: overstated.**
   - **P2** absorb × in_combat: generic lift. Hostile spells are at 0.70 and potions at 0.74 at picks, so 0.96 vs 0.59 only says "combat item". It is defensible only by analogy with damage → in_combat.
   - **P5** magicka_deficit × weapon_melee: the prose supports it, but doc 11 warns the deficit is caused by the casts before the pick, and weapon_melee also hits every warrior's weapon. Not "high".
   - **P10** downtime × movement_speed: 6 picks. Food is at 0.80 and armour at 0.94 downtime at picks, so this is any out-of-combat pick. It is a hand judgement and belongs in the dense block.
   - **P11** target_health_low × soul_trap: HUD-visible folk knowledge with no data. Acceptable.
   - **P12** target_caster × damage_magicka: it rides on hidden rows on shock spells.
   - **R8**: wrong, see 5.

8. **Arcane Anchor: CONFIRMED known.** It is in roadmap.md:830 and doc 10:196 ("the roadmap's known bug"). The memory note covers it. All 33 picks are menu picks.

**Verdict:** the core findings hold (absorb orphan, quarterstaff typing, magicka prose mismatch, misroutes). Wrong: R8/banish, the loadout_two_handed consequence and the "959 warhammer" count. The "obvious" pairs P2, P5 and P10 rest on confounded lift and should not be marked high/obvious.
