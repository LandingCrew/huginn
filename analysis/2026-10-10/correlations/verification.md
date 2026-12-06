# Verification of report.md (need x effect correlations)

2026-10-10, written by an independent verifier agent. Read-only on the repo. I wrote my own checks from `tools/replay` `iter_v3` and did not rerun `analyze.py`. They were:
- a one-feature conditional logit (uniform weights, carries-j plus carries-j x high, Newton, Wald CI);
- plain observed vs expected counts per side;
- a circular-shift test with uniform weights;
- a placebo that transplants each launch's need rows from another launch.

**Verdict: the method and the counts hold up, but two headline readings do not.**
- downtime -> food is the in-combat contrast under another name.
- The "causal-looking" labels are overclaims.
- Thirst is not a LoreRim sensor gap: it is a stub.

## Wrong

1. **downtime -> kind_food is "strongest, robust, causal-looking": WRONG as stated.**
   - Downtime is below 0.25 at 305 of the 305 in-combat key+wheel picks. Its low side is in-combat picks.
   - The report's own `pairs.csv` (out_of_combat row) gives lift 1.12, p 0.82. My conditional logit, out of combat only, gives 1.19 [0.36, 3.99].
   - So this is the same signal as in_combat -> kind_food 0.11. The two are nearly collinear. Seeding in_combat x kind_food (section 4) and also crediting downtime x kind_food counts one fact twice.
2. **"Thirst ... a sensor gap on LoreRim's survival mod": WRONG mechanism.**
   - `src/core/NeedEvaluator.cpp:82` has `case N::thirst: return 0.0f; // deferred`.
   - `configs/Huginn.ini:655` says "thirst: deferred, no sensor yet (reads input 0)".
   - Huginn never reads thirst. The facts are right: thirst is 0 in all 4,328 records, and the Waterskin has 26 non-repeat picks (15 key, 4 wheel, 7 menu).

## Confirmed

- **Counts.**
  - Picks: key 412 -> 392, wheel 135 -> 134, menu 143 -> 110.
  - Repeats: 21 (18 key / 1 wheel / 2 menu; 2 of them are Arcane Anchor).
  - Arcane Anchor: 31 menu picks dropped beyond those.
  - Not in the catalog: 2. Nothing records: 3,638.
  - Minor: "every context pipe.ok = 1 and heldFull = 1" is false (9 and 4 contexts), but none of them is a pick.
- **Hunger >= 0.5 at 3 picks.** This is a curve setting on a coarse input.
  - SMI is installed, so the input is stage/5. The observed inputs are 0.2, 0.4, 0.6 and 0.8 only.
  - `hunger = quadratic 0 1` maps stage 3 to 0.36, so only stage 4 (0.64) crosses 0.5.
- **The bootstrap over-fires.** On my statistic, rotated needs give 12–18% of testable pairs with an interval excluding 1; placebo needs give 13–16%. The report's 12% is the low end.
- **The circular shift is roughly calibrated.** On transplanted placebo needs, 5.0–6.7% of tests give p < 0.05, slightly liberal. Phase co-trends inside a launch are not tested by this.
- **Excluding nothing records is justified** for this statistic: they exist only at onset (doc 9). But the lifts are then preferences conditional on a pick, not θ against u0.
- **Gated rows.**
  - Healing's restore_stamina is the Respite row, `T.HasPerk(000581F9)` (cap 0.044).
  - Ice Spike 0002B96C's control_paralysis is Deep Freeze, `T.HasPerk(000F3933)`.
  - Both are perk-gated rows counted as always firing. Within combat, target_humanoid -> control_paralysis is null (1.13, p 0.71), so it should not count among the 10 supported.
- **health_deficit -> restore_health, in combat:**

  | source | conditional logit | picks hi / lo (expected) | report |
  |---|---|---|---|
  | key+wheel, in combat | 13.9 [3.8, 51] | hi 34 (14.3) / lo 3 (7.4) | 5.3 |
  | key+wheel, all, uniform weights | 3.2 [1.6, 6.5] | -- | -- |

  Out of combat it is null (0.82).
- **in_combat -> kind_food:** conditional logit 0.07 [0.03, 0.17].

## Unsupported or overstated

- **Menu lift of 18.9 on 9 picks.**
  - 9 decisions with high need: 6 restore_health picks against 1.1 expected. 4 of the 6 are Fast Healing, from 4 launches and 9 distinct contexts.
  - The direction is real (Poisson P ≈ 0.001), but the magnitude is a shrinkage artefact: the conditional logit diverges (87.7 [12, 637] without food).
  - A heal picked from the menu also implies the page lacked one (eligibility skew).
- **restore_pending_health -> restore_health 0.30, p 0.0005.**
  - It rests on 10 decisions: 1 pick against 2.4 expected.
  - My uniform-weight shift test gives p 0.036. The report's p 0.0005 leans on the slot-0 position weight given to override-slot potions (flags 87).
  - It is not caused by the repeat filter (no restore_health repeats were dropped while restore was pending). Weak support.
- **stamina_deficit -> restore_stamina "contradicted".**

  | exclusion | conditional logit |
  |---|---|
  | none | 0.22 [0.12, 0.42] |
  | Healing excluded | 0.24 [0.11, 0.49] (holds; food drives it) |
  | food excluded | 0.37 [0.14, 1.02] |
  | food and Healing excluded | 0.50 [0.09, 2.8], 8 picks |
  | in combat, Healing excluded | 0.57 [0.16, 2.1] |

  This is confounded, not evidence against the pair. It should read "untestable".
- **magicka_deficit -> kind_weapon "causal-looking".**
  - Conditional logit 2.2 [1.4, 3.6]. 57 of the 62 picks are Staff of Wandering Stars.
  - Without it: 3.7 [0.7, 20], 5 picks.
  - The report's "in combat 2.4, p 0.008" has q 0.38, which fails its own BH rule.
  - It is a one-item, cast-then-staff sequence. The association is confirmed; causality is not.
- **"Equal to exp(β) of a conditional logit."** Mantel-Haenszel only approximates it, and with position weights it is not Mantel-Haenszel at all. Minor.
- **Section 3's tally of 10 supported** includes 4 single-item pairs (quarterstaff x3, Ice Spike) and combat co-movers. Only health_deficit -> restore_health in combat survives as a need-specific pair.
