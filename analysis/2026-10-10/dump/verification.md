# Verification of the dump audit (2026-10-10)

Independent re-read of `Huginn_All-20261010-2116.csv` with my own readers (scratchpad, not the audit's scripts), plus EffectMapper.cpp, EffectRules.cpp, doc 9, doc 11, effects.csv and needs.csv. In-scope forms: 24,494, the same per-kind split as the report.

## Verdict
Mostly sound. The direction of every headline holds, and two get stronger evidence here: the shock bane inflation, and the 5% paralyze proc. Several counts and one comparison are wrong or loosely labelled. The "(Improved)" misroute count is about 2× too high. Two fixes go beyond what the docs and code support: M3 extends doc 9's decision, and C2 needs columns that do not exist yet.

## 1. Conditions
- **The mapper does not read conditions. CONFIRMED.** `EffectRecords.h` has no conditions field. Conditions exist only in the dump writer (`src/effect/EffectDump.cpp:27,311-314`). Hidden rows are kept by family through `HiddenWhitelisted`, which includes control (`EffectMapper.cpp:396-408,690`).
- **Doc 9 decision. CONFIRMED, with a scope caveat.** Doc 9:277 says "hidden perk-conditional effects (Impact stagger) are not used for now". The Impact row 000153D3 has flags 00208000 (hidden), so keeping it contradicts the decision.
  - 383 forms carry caster-perk rows only through visible rows: Cremation, and 554 of the 598 "(Improved)" rows. The decision's wording does not cover those.
- **Impact: 422. The number is mislabelled.** 509 in-scope forms keep the row: Staff 305, Scroll 103, Spell 101. 344 get control_stagger only from it. The 422 is the audit's "every stagger row is gated" count, not the number of carriers.
- **8719DC31 on 776 weapons. CONFIRMED.** Example: Imperial Sword of Shocks, base 25, bane row 50; the cap takes the max.
  - The cause holds too. Leaving 8719DC31 out of the shock population moves a 30-point shock spell from the 0.13 to the 0.32 percentile, and a 60-point one from 0.56 to 0.88. Fire is at 0.34 / 0.88 and frost at 0.34 / 0.91.
- **"0.219 vs the Paralyze spell's 0.238". WRONG comparison.** The proc's median of 0.219 over 391 weapons is right. But 0.2376 is the median of all spells in control_paralysis, which is mostly perk-gated Deep Freeze rows. The spell actually named Paralyze grades 0.085. So the 5% proc outranks the real Paralyze spell: the problem is worse than stated.
- **Stagger from gated rows only, 1,263 of 1,448. CONFIRMED within bounds.** All 1,448 in scope, and 1,333 have every kept stagger row conditioned. The complementary ActorTypeNPC==1/==0 pairs explain the gap.
- **3,924 inflated forms. Order CONFIRMED, exact count UNSUPPORTED.** My gate parse gives 3,477 to 4,235 (presence 2,619 to 3,367; magnitude 858 to 868), depending on whether target gates on target-named columns count.

## 2. Misroutes
- **8717D82B, 589 weapons. CONFIRMED.**
  - Route is `name`; the row is a Health ValueModifier with det=0, and its text reads "deals 20 magic damage to undead".
  - StrongName overrides restore-family data routes (`EffectRules.cpp:888,979-990`). Without it the row falls to restore_health.
  - Weapons are 602 of the 688 turn-undead forms.
- **"(Improved)": 554 forms. WRONG count.** The 598 rows, 554 forms, 78 MGEFs and 375 HasPerk rows all check out. But only 225 forms are routed by name, plus about 40 by keyword. Many rows are correctly routed by data or description (Fear (Improved) → weakness_armor, Rally, Shadow Drain).
- **Nox/WB, about 98 forms. CONFIRMED with exceptions.** Clear misroutes: Mind Vision, Race Against Time, Reveal Secrets, Gather Shadows, Thoughtsteal, Dispel Magic, Visions: Healing, Consecrate Dead, Aura: Might, Nightmare 8702394E/874F457D. Exceptions:
  - Aura: Thorns is not kept (effectKept=0).
  - King's Heart (heals 5/s), Sunlight Targe (deals damage) and Possession ("in a frenzy") are arguable.
- **000F52AB, 58 forms. CONFIRMED.** Staff 48, Spell 5, Scroll 5; the route is keyword, the script is ReanimateAshPile, and all 58 forms also carry summon_reanimate.

## 3. Payloads
- **The wrapper's duration is never read. CONFIRMED.** At `EffectMapper.cpp:620-631`, MakeRow receives the payload row only.
- 137 forms CONFIRMED.
- 113 is right when counting "any payload row ≤1 s under a ≥10 s wrapper". Counting each form's longest payload row gives 93.
- Medians CONFIRMED except fire: I get 0.374 (n=22), not 0.269.

## 4. Weapons
- **Quarterstaff. CONFIRMED and reconciled.** In scope there are 811 warhammer, 146 battleaxe, 4 mace and 2 sword (963 in all). The earlier "813/146 of 959" counted every playable type-6 form, including 2 warhammer-keyword forms that are not in scope.
- **Halberd. CONFIRMED.** 518 of 520 land in battleaxe.
- **Other counts are off:**
  - pike is 473, not 519;
  - spear is 574: 459 sword plus 115 Spear2H in greatsword, which the report omits;
  - shortsword is 568, not 583.

## 5. Grading
- **CONFIRMED:**
  - fortify_skill_<school>: potions 0.034–0.036 vs Armor 0.54–0.56;
  - resist spells: 0.008–0.015;
  - shock spells 0.38–0.40 vs fire 0.77 and frost 0.78;
  - concentration: fire 0.36 vs 0.77, restore_health 0.12 vs 0.43.
- **WRONG:** resist scrolls are 0.048–0.054, not "0.008–0.017" (report §7 row 3, G1).

## 6. Unmapped
- **261 CONFIRMED** (233 unmapped plus 28 wrappers).
- **Named gaps CONFIRMED** for Meridia's Retribution (5), Resist Freezing Water 01002EE9 (9, wrapper not kept), Soul Gem Evocation, Konahrik's Privilege, Focused Mind, Devastate, and Bound Daedric Crescent (6601A0A2).

## 7. Needs
**CONFIRMED.** Only target_construct, target_monster and target_spectral appear in no `obvious_needs`, as doc 9:241 says. survival_fatigue is carried by 0 forms.

## 8. findings.csv
- **No fix adds a hand weight.**
- **C2:** no `bane_*` column exists in EffectColumns or any cap. Doc 9:240 lists bane as a gap, so C2 is a column addition (a count and static_assert change), not a rule fix.
- **C3, scaling by the chance in the condition:** derived and sound for literals (all 3,033 GetRandomPercent comparisons are literals). Two caveats:
  - 403 kept rows mix GetRandomPercent with OR, so the parser needs Skyrim's OR-before-AND precedence;
  - over-time effects re-roll.
- **M3** cites doc 9 to drop visible "(Improved)" rows, but that decision covers hidden rows only. The user has to decide this.
- **G2's** fitted channel constant is derived, not hand-set. That is fine.
