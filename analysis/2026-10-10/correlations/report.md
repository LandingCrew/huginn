# Need x effect correlations from real picks (pre-work for R6)

2026-10-10. Written by the correlations agent and saved by the main session, because the agent could not write report files. Not yet verified.

Offline and read-only on the repo. Input: `traces/2026-10-10/selections-v3-after-trace-04.jsonl` (a snapshot of the live v3 log, builds 0.23.15–0.23.26), read with `tools/replay` `iter_v3`. Scripts: `analyze.py` runs the fit (~4 min, single-threaded); `postprocess.py` adds the sample-size columns. Outputs are in this folder.

**What this is:** for each (need, effect column), the evidence in the player's own picks that the effect is chosen more (or less) when the need is high than when it is low, after accounting for what was on offer.
- It is marginal: one column at a time, not the joint θ fit.
- It cannot replace R6. It can rank pairs, flag contradicted priors, and suggest where to start the dense block.
- Lines marked *(inference)* are the agent's reading, not something the data shows directly.

## 1. Data

| | count |
|---|---|
| decisions in the file | 4,335 (reader damage: none) |
| excluded: Simonrim character | 7 |
| LoreRim character `FEFD1B039AC78799`: key / wheel / menu / nothing | 412 / 135 / 143 / 3,638 |
| picks dropped: 30 s repeats | 21 |
| picks dropped: Arcane Anchor (transient tome spell, no cap) | 31 (all menu) |
| picks dropped: chosen item not in the catalog | 2 |
| **picks used: key / wheel / menu** | **392 / 134 / 110** |
| launches | 11 (2026-10-09 14:12 to 2026-10-10 22:39) |
| logged time (first to last record per launch) | 8.6 h; 61 key+wheel and 13 menu picks per hour |

Every context had `pipe.ok = 1` and `heldFull = 1`, so no H \ A merging was needed.

The need vector at a press is the state **before** the press. For example, 84 of 84 key presses of the quarterstaff read `loadout_two_handed = 0`. This matters for the loadout section.

## 2. Method

**Choice sets** (doc 9, P11; doc 11's caveats):
- **Key and wheel:** the page, i.e. the rows with `shown` (8 rows, 7 in nine cases).
  - This includes lock-held rows that are no longer eligible.
  - The chosen row's `eligible` flag is never read.
- **Menu:** the held rows that are neither shown nor equipped, plus the chosen row (69 rows on average).
  - 11 menu picks were of an item that was on the page. They are kept, with the chosen row added.
- An item carries an effect when its cap(i) for that column is non-zero. This is presence, not the graded value, which doc 11 warns cancels Feather.

**Statistic:**
- s_dj is the share of decision d's choice set that carries column j.
  - On key and wheel, each row is weighted by the pick rate of its key position, to absorb position bias.
  - Key 1 takes 47% of key presses; wheel positions are about flat.
- O_dj = 1 if the pick carries j.
- OR = Σ O(1−s) / Σ (1−O)s. This is the Mantel-Haenszel odds ratio for matched sets, equal to exp(β) of a conditional logit with the single feature "carries j". A page crowded with j-items neither inflates nor deflates it.
- **lift = OR(need ≥ 0.5) / OR(need < 0.25)**. These are the episode onset and expiry thresholds; the band between them is dropped.
- Each side is shrunk by one pseudo-unit of exposure toward the column's pooled OR, so a thin side pulls the lift toward 1.

**Uncertainty:**
- A 95% percentile bootstrap that resamples whole launches.
- **The bootstrap alone over-fires.** The check: rotate the need sequence against the pick sequence within each launch, which breaks the alignment but keeps the bursts. Under that null, 12% of testable unpaired pairs (322 of ~2,600) still had an interval excluding 1, not 5%.
- So every decisive verdict also needs a circular-shift permutation p-value (2,000 rotations):
  - for an effects.csv pair, p < 0.05;
  - for a candidate, Benjamini-Hochberg q < 0.10 over the testable unpaired pairs of that source.
- A pair whose interval excludes 1 but which fails the permutation test is reported as "inconclusive (leans toward/against)".

**Testable** means all of:
- at least 5 exposed decisions on each side;
- at least 5 picks carrying j in total;
- picks plus expected picks of at least 2 on each side.

Below that the verdict is "no evidence (too few)". If one side is never exposed, it is "no evidence (no exposure)".

**Sign.** Ten effects.csv pairs are meant to be negative ("(negative)" in needs.csv); for these a lift below 1 counts as support:
- `restore_pending_*` x restore/regen;
- healing_blocked x restore_health;
- target_magicka_low and loadout_shield x ward;
- mounted x kind_spell.

**Nothing records.** Doc 9 treats nothing as the outside option chosen over the page at the onset of the episode's own need.
- There is no matching record when the need is low, so adding them to the high side would bias every pair of that need downward by construction.
- They are therefore kept out of the lift and reported as counts:
  - `nothing_k_jshown`: nothing records of need k with a j-item on the onset page;
  - `answers_k_j`: picks of j made while k's episode was open.

**Sensitivity runs:**
- uniform weights (no position offset);
- wheel only;
- key+wheel split into in combat (≥ 0.5) and out of combat (< 0.25), which controls the largest confound.

**Sample size:** the larger of two estimates, both assuming the point estimate holds:
- the picks needed for the bootstrap interval to clear 1 (log-width shrinking as 1/√N);
- n·(1.96/z_p)², the picks needed for the permutation p to fall below 0.05.

Converted to hours at the current pick rate. This is rough planning, not a power analysis.

## 3. effects.csv pairs (264): verdicts

| verdict (key+wheel or menu) | pairs |
|---|---|
| supported | 10 |
| contradicted | 6 |
| inconclusive | 44 |
| no evidence: too few picks | 76 |
| no evidence: no exposure | 128 |

**Why 128 pairs could not be tested:**
- **66: the need was never ≥ 0.5 at any pick.** The needs: thirst, fire/frost/shock_damage_rate, underwater, falling, mounted, the three workstations, merchant/ore crosshair, ally_injured, follower_present, healing_blocked, vampire_sun_exposure, ammo_low, loadout_archery/shield, sneak_detected, and target dragon / giant / werebeast / element_shock.
  - **Thirst never left 0 across 636 picks, yet the Waterskin was picked 26 times.** *(inference: a sensor gap on LoreRim's survival mod; worth a look before R6.)*
- **62: the need was high but no item with the effect was held or shown.** Examples: night eye, light sources, calm/fear, spell absorb, cure disease. More play does not fix these: the items have to be carried, or the situation has to occur.

With the bootstrap rule alone, 24 obvious pairs looked decisive against 6.2 expected by chance. The permutation test is applied below.

### Supported

| need -> effect | key+wheel lift [95% CI], p | picks hi/lo (expected) | menu | notes |
|---|---|---|---|---|
| downtime -> kind_food | **6.4** [2.0, 15.2], p 0.0005 | 60/16 (30/24) | **3.4** [1.1, 10.7], p 0.0015, 22/2 | Strongest pair. Holds on key, wheel and uniform. 19 distinct foods. |
| health_deficit -> restore_health | 1.8 [1.2, 2.5], p 0.11 (leans) | 49/20 (29/13) | **18.9** [3.2, 121], p 0.0005, 6/3 | Also supported by uniform (2.7) and **in combat only (5.3, 34/3, p 0.0005)**. Healing 24, potions 20+. |
| restore_pending_health -> restore_health (−) | **0.30** [0.15, 0.68], p 0.0005 | 1/81 | no exposure | The negative prior holds: no second heal while one is running. |
| in_combat -> summon | 2.9 [1.6, 6.6], p 0.006 | 56/34 | 2.5, p 0.005 (CI spans 1) | 5 summons. |
| enemy_mid -> summon | 2.5 [1.3, 7.5], p 0.007 | 21/64 | 2.6, p 0.004 (CI spans 1) | Inconclusive within combat (1.4): mostly the in_combat effect. |
| in_combat -> weapon_damage | 4.2 [2.6, 6.6], p 0.0005 | 90/27 | too few | 85 of the 90 picks are the quarterstaff. |
| in_combat -> damage | 1.1 (null) | 50/14 | **7.5** [1.8, 26], p 0.016, 6/2 | Menu only. On the page, damage spells are offered heavily and picked at par. |
| enemy_close -> weapon_melee | 2.2 [1.1, 6.1], p 0.04 | 20/90 | too few | Quarterstaff. Inconclusive within combat. |
| target_archer -> weapon_melee | 2.4 [1.1, 4.4], p 0.02 | 12/105 | too few | Quarterstaff; moves with combat. |
| target_humanoid -> control_paralysis | 2.1 [1.0, 6.1], p 0.02 | 22/13 | too few | **Ice Spike alone**, which the catalog gives control_paralysis and control_slow. *(inference: likely a mapping quirk; check `hg cap 0002B96C`.)* |

Read honestly, only **downtime -> food** and **health_deficit -> restore_health** (with restore_pending as its brake) are both robust and causal-looking. The summon and weapon pairs are real, but they are associations with fighting in general, carried by in_combat and its co-movers.

### Contradicted

| need -> effect | key+wheel lift [CI], p | picks hi/lo (exp) | why *(inference)* |
|---|---|---|---|
| stamina_deficit -> restore_stamina | **0.24** [0.13, 0.72], p 0.0045 | 20/98 (23/46) | Holds both in combat (0.19) and out of combat (0.41). **On LoreRim, Healing carries restore_stamina, and so do most foods** (Carrot, Potato Soup, Raw Crab Meat). So restore-stamina picks are heals and downtime food, not answers to low stamina. There were only 3 stamina-potion picks. |
| magicka_deficit -> regen_magicka | **0.10** [0.04, 0.22], p 0.003 | 2/11 | Foods eaten in downtime at full magicka. |
| magicka_deficit -> fortify_vital_magicka | 0.10 [0.03, 0.67], p 0.003 | 3/5 | Foods. |
| health_deficit -> fortify_vital_health | 0.20 [0.07, 0.42], p 0.0065 | 2/10 | Foods (steaks). |
| hands_empty -> kind_weapon | 0.27 [0.13, 0.58], p 0.0085 | 7/110 | With empty hands the player reaches for Healing first (section 4). |
| loadout_two_handed -> defense_armor | 0.36 [0.14, 0.92], p 0.016 | 14/16 | Oakflesh is cast before the staff comes out: order (doc 11), not dislike. Not significant within combat. |

**Leaning against** (the CI excludes 1, permutation p 0.05–0.2), all explained by food:
- poisoned / target_arthropod -> resist_poison;
- loadout_conjuration / destruction -> regen_magicka;
- boss_fight -> fortify_vital.

**The common thread: food carries restore / regen / fortify / resist columns and is eaten in downtime.** θ for those pairs will be dragged negative unless the model can tell food from the effect. Either a kind_food x in_combat term handles it, or downtime x kind_food absorbs the food picks.

## 4. Candidate new pairs (unpaired, q < 0.10)

After deduplicating columns that come from the same picked items (the quarterstaff alone lights up 8 weapon columns):
- key+wheel: 45 positive and 80 negative;
- menu: 20 positive and 17 negative.

The bootstrap rule alone would give about 322 key+wheel and 68 menu hits by chance. The full list, with robustness columns, is in `candidates.csv`.

### Causal-looking

| need -> effect | lift [CI], q | picks hi/lo (exp) | robustness | plausibility |
|---|---|---|---|---|
| **magicka_deficit -> kind_weapon** (warhammer, melee: clones) | **3.7** [2.3, 5.0], q 0.011 | 62/44 (38/57) | Key 3.0, wheel 5.0, uniform 2.1. **In combat only: 2.4, p 0.008.** | needs.csv's text names "staff / weapon (attack that costs no magicka)", but effects.csv pairs only kind_staff. **Suggests adding magicka_deficit x kind_weapon or weapon_melee.** It is one item: the quarterstaff is 57 of the 62 picks. Doc 11's caveat applies: the casts before the pick produce the deficit. |
| drain_health -> kind_potion | 6.6 [1.0, 29.8], q 0.027 | 10/24 (6.7/47) | Both splits p ≈ 0.006 (CI spans 1). | Restore-health potions against a damage-over-time. The existing drain_health x restore_health pair leans the same way (2.2, p 0.04). |
| stamina_deficit -> survival_thirst | 2.8 [1.2, 5.3], q 0.085 | 11/17 (2.8/11) | Out of combat 3.6 (q 0.067); menu p 0.0005 (CI spans 1). | The Waterskin and soups. *(inference: this may be the player's real stamina answer, if LoreRim's drinks restore stamina.)* |
| sneaking -> school_illusion | 9.1 [1.5, 47], q 0.011 | 6/6 (3/21) | Out of combat 28.6 (q 0.04). | Muffle 4 times (the obvious pair sneaking x stealth_muffle has too few picks) and Fury twice, as a frenzy opener from stealth. Tiny sample. |
| hands_empty -> school_restoration | 5.7 [2.7, 12.0], q 0.011 | 12/62 (3/65) | Out of combat 4.9. | Healing is the first thing put in an empty hand. *(inference: a habit after a load or sheathe; possibly a load artefact.)* |

### Probably confounded or mechanical

| need -> effect | lift, q | why it is likely not a new pair |
|---|---|---|
| in_combat -> kind_food (and consumable / survival / restore / fortify_vital / regen) | 0.11 [0.04, 0.37], q 0.011; menu 0.34, q 0.04 | Real: no eating in combat. It is the mirror of downtime -> food, and **the one negative worth seeding** (in_combat x kind_food). Potions alone are at par in combat (1.5, CI spans 1). |
| in_combat / enemy_count / target_humanoid -> warhammer | 3.9–4.7, q 0.011 | The quarterstaff, once per combat co-mover. |
| magicka_deficit -> resist / survival / consumable / regen (−) | 0.10–0.23 | Food at full magicka in downtime. |
| loadout_conjuration -> warhammer | 2.3 [1.7, 4.0], q 0.067 | Summon then quarterstaff: doc 11's sequence. A recency matter for R6, not a need. |
| loadout_two_handed -> duration-type spells | 4.8 [2.3, 12.4] | Mechanical: an equipped item is not a candidate. |
| diseased -> resist (resist foods) | 4.5 [1.4, 11.1], q 0.07 | Long debuff stretches are out of combat, and those foods carry resist. The user dropped diseased x resist_disease on purpose; don't re-add it. |
| regen_suppressed -> armour_weight_clothing (menu) | 4.2, q 0.009 | An outfit change during a long debuff: time, not need. |
| restore_pending_stamina -> restore_health (menu) | 3.6, q 0.009 | Healing restores stamina, so it is self-referential. |

## 5. Gear and loadout

**Loadout needs** read the hands before the press, so these mean "what is in hand -> what is picked next":
- two-handed (the quarterstaff) -> spells next (4.8x);
- a conjuration spell in hand -> the quarterstaff (2.3x);
- empty hands -> Healing (5.7x).

These are alternation and sequence, partly mechanical because the equipped item is excluded. The effects.csv loadout pairs:

| loadout pair | verdict |
|---|---|
| loadout_two_handed x restore_stamina | inconclusive: 1.6, p 0.13; ~350 picks (~6 h) to decide |
| loadout_two_handed x defense_armor | contradicted (order) |
| loadout_two_handed x fortify_vital_stamina | leans toward: 4 picks of Half Bread |
| loadout_*_school x regen_magicka | leans against (food) |
| loadout_school x fortify_skill_school | no exposure |
| loadout_destruction / conjuration x restore_magicka | too few picks: few magicka potions carried |

**Worn armour** (`gear.csv`, 19 worn columns vary) shows no usable signal.
- Every hit lines up with an outfit phase: the robes / hood / defence-enchanted set worn in 75–85% of picks, against the earlier light-armour set. Each phase coincides with a stretch of play and a spell list.
- These rows have bootstrap intervals only, with the 12% false-hit rate, so treat them as descriptive.
- *(inference)* Gear effects would need either outfits in rotation or a gear x need interaction.

## 6. Sample size (effects.csv pairs, key+wheel)

| status | pairs | notes |
|---|---|---|
| decided | 16 | -- |
| inconclusive, ≤ 2 h | 4 | enemy_count x summon, boss_fight x summon, boss_fight x fortify_vital (leans against), combat_onset x summon (p 0.017, CI touches 1) |
| inconclusive, 2–10 h | 6 | drain_health x restore_health (~3 h); poisoned/arthropod x resist_poison (~4–5 h, likely to contradict: food); loadout_two_handed x restore_stamina (~6 h); physical_damage_rate x restore_health (~10 h); target_health_low x control_paralysis (~9 h) |
| inconclusive, 10–30 h | 8 | -- |
| inconclusive, > 30 h or effectively null | 26 | Effectively null at this rate: in_combat x defense_armor, boss_fight x timing_over_time, enemy_far x delivery_aimed, drain_stamina x restore_stamina, target_archer x defense_armor |
| too few picks | 76 | 23 need more than 30 h. Many are limited by how often the need is high. Example: hunger x survival_hunger has lift 4.8 and p 0.0005, but hunger was ≥ 0.5 at only 3 picks, against 46 downtime food picks. *(inference: the hunger curve sits too low for LoreRim.)* |
| no exposure | 128 | The items have to be carried, or the situation has to occur |

Six to ten more hours of the same play settles about 10 more obvious pairs. Most of the rest are bounded by sensors, curves or inventory, not by volume.

## 7. Nothing records (3,638)

`needs_nothing.csv` compares unanswered episodes against picks made while each need's episode was open. This is the outside option's footprint, u0 in doc 9.

| need | nothing | picks while open | reading *(inference)* |
|---|---|---|---|
| darkness | 508 | 335 | The noisiest outside option. Light items are barely held (vision_light 2/0 picks). |
| magicka_burn | 363 | 48 | Fires on every cast. |
| surrounded | 284 | 59 | |
| enemy_mid / enemy_close | 269 / 261 | 156 / 81 | Range flicker. |
| health_falling | 170 | 25 | |
| drain_health | 160 | 25 | |
| stamina_burn / restore_pending_stamina | 154 / 152 | 14 / 48 | The latter follows every Healing cast. |
| magicka_deficit | 60 | 186 | Mostly answered, by the quarterstaff. |
| health_deficit | 20 | 100 | Answered. |

Expect a large u0 on the combat-flicker needs and on darkness. One limit on these counts: there is one nothing record per episode, but picks-while-open counts every pick, and one episode can hold several.

## 8. Caveats

- **Marginal, one column at a time.** An item's columns move together, so a lift belongs to the items behind it (see `items_high_list`). Many associations come from one item: the quarterstaff, Healing or Ice Spike.
- **One character, 11 launches, one playstyle** (a mage with a quarterstaff). Progression is confounded with time. Permuting within a launch helps, but phases inside a launch remain.
- **The page is steered by the old engine's context rules**, which already encode many obvious pairs.
  - The position offset removes position bias, but also part of the real effect; uniform lifts run higher.
  - The wheel and menu picks are cleaner, but menu picks are few: 110.
- **`shown` is not proof the page was seen**, and lock-held ineligible rows sit inside the key choice sets.
- **The bootstrap over 11 launches under-covers**; the permutation test controls false positives. BH q assumes independent pairs, which they are not, so read q as a ranking.
- **in_combat, combat_onset, enemy_*, target_* and the loadout needs co-move with almost everything.** They are flagged in the `confound` column. Few combat pairs survive within combat. downtime is the out-of-combat mirror of the same confound.
- **Food is the hidden confound** for every restore / regen / fortify / resist pair.
- **Presence, not grade:** effect strength is ignored here, as doc 11 discusses.
- **Mapping oddities to check:**
  - Ice Spike carries control_paralysis;
  - Healing carries restore_stamina;
  - thirst never fires;
  - hunger is almost never ≥ 0.5.

## Files

| file | contents |
|---|---|
| `pairs.csv` | One row per need, effect and source (key+wheel, menu, key, wheel, uniform, in combat, out of combat). Covers all 264 effects.csv pairs plus unpaired pairs with at least 3 picks. Columns: n_high/low, picks_high/low, exp_high/low, or_high/low, lift, ci_lo/hi, verdict, p_shift, q_bh, extra picks/hours (+ basis), item lists, confound flag, nothing/answer counts. |
| `obvious_pairs_verdict.csv` | One row per effects.csv pair: the overall verdict, plus verdicts and numbers for every source and stratum. |
| `candidates.csv` | Unpaired pairs passing q < 0.10, deduplicated, with robustness columns. |
| `gear.csv` | Worn-armour effect x picked effect (descriptive only). |
| `needs_nothing.csv` | Per need: nothing records, picks while open, and picks with the need high or low. |
| `results.json` | Counts, filters, rates, slot weights, the permutation-null calibration and the verdict tallies. |
| `analyze.py`, `postprocess.py` | Run `python -I analyze.py`, then `python -I postprocess.py`. Single core, ~4 min; run at low priority while the game is up. |
