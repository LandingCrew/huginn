# Glossary

The words the architecture docs use, and the codenames found in older docs, commit messages and logs.
The pages themselves avoid the codenames; this list is here so old material stays readable.

## Terms

**b, the item bias.**
A learned number per item that captures a habit, such as a favourite sword, beyond what its effects explain.

**Bootstrap.**
`Huginn_Bootstrap.json`: the starting weights, fitted offline from logged play.
Without a usable bootstrap, Huginn falls back to the old engine's ranking.

**Candidate.**
Anything the player could use right now and that the pipeline is considering: a spell, potion, scroll, weapon, and so on.

**Capability, cap(i).**
A row of numbers describing what item i does, one per effect column, each graded against every other item in the load order.

**Challenger rule.**
The rule that keeps an item on its key unless another item beats it by more than the uncertainty in both scores.

**Coverage, covered(i).**
How much of an item's effect is already running on the player, from 0 to 1.

**Cross-features.**
Numbers about an item worked out at run time rather than stored in the catalog: overheal, charge left, stack size, ammo fit, coverage.

**Effect catalog.**
The table of every item's capability, built once when the main menu first opens.

**Effect column.**
One kind of effect, such as `restore_health` or `resist_fire`. The full list is [`9-data/effects.csv`](9-data/effects.csv).

**Facet.**
A yes-or-no question asked of an item's effects, such as "does it restore health?". The filters, slot classes and labels use facets instead of hand-written categories.

**Forced run.**
A pipeline run triggered by a change the sensors cannot see, such as a learner update or a label waiting to change.

**Live values.**
An item's numbers as this character would use it now, with perks, skills and tempering applied.

**μ (mu), the score.**
The number each candidate is ranked on. Higher is better.

**Need, need vector.**
Nearly a hundred numbers, each from 0 to 1, saying how much the player needs something right now: health, light, a lockpick. The full list is [`9-data/needs.csv`](9-data/needs.csv).

**Override.**
An emergency rule that claims a key directly, such as very low health or drowning.

**Page.**
One set of keys. The player can switch between pages.

**Scoped need.**
A need whose weights count only for the items that obviously answer it.

**Selection log.**
The record of every decision: what was needed, what was shown, what was held, and what was picked.

**Slot class.**
What a key accepts, such as healing or a melee weapon.

**θ (theta).**
The learned weights: how much meeting each need with each effect column is worth to this player.

**Wildcard key.**
One key per page that shows an item the system is unsure about, to learn what the player thinks of it.

## Codenames

The old engine was removed in 0.24.57; these names survive in older docs, logs and commits.

**Engine A.**
The old engine's learning score added to the current score as one extra term. It was live only with `[Scoring] bLegacyLearnFeature = 1`, a switch removed in 0.24.57.

**Engine B.**
The current score without that term. The default since 0.24.17, and the only engine since 0.24.57.

**D2.**
The variant of the offline fit that kept the old engine's learning score as a feature; the same thing as engine A's extra term, `ln learn mult`.

**Shadow.**
Running engine A beside engine B and logging its pages without showing them (`[Scoring] bShadowLegacy`, 0.24.17 to 0.24.56).

**FALLBACK.**
Ranking on the old engine's utility when there was no usable bootstrap, until 0.24.57. Since then the copy of the bootstrap built into the DLL is read instead.

**R1 to R11.**
The steps of the engine rewrite, 2026-10 to 2026-11. R6 was the offline fit, R8 the new learner going live, R11 the switch from the old classifiers to the effect catalog.

**Doc 9.**
[9-context-as-learner-input.md](9-context-as-learner-input.md), the design the current engine is built on.

**Cosave records.**
Sections of the SKSE cosave: **HCID** (character and learning clock), **THTA** (θ), **BIAS** (b), **DISC** (items seen, for the discovery boost) and **BNDW** (the old learner; no longer written since 0.24.57, and skipped when an old save is loaded).
