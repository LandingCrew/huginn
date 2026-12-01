# Huginn Recommendation Pipeline

**Source audit: v0.24.32, 2026-11-18.** This page describes the current
implementation. The phased design and historical decisions are in
[9-implementation-map.md](9-implementation-map.md); outstanding defects are in
[12-source-audit.md](12-source-audit.md).

## One update

```text
UpdateHandler -> OnUpdate
  world-loaded guard
  state polling + NeedMonitor + subsystem/registry maintenance
  SelectionLogV3::Tick + SelectionTracker::Update
  apply pending live effect grading
  outer skip gate
    PipelineCoordinator::RunPipeline
      GatherState -> ResolveDisplayPage -> inner skip gate
      LogStateTransition -> EnrichElementalDamage -> ScoreCandidates
      AllocateAndLock -> ShadowLegacyPages -> DeriveDisplayLabels
      UpdateCaches -> PushDisplay -> LogRecommendations
```

Sources: [`UpdateLoop.cpp`](../../src/UpdateLoop.cpp),
[`PipelineCoordinator.cpp`](../../src/pipeline/PipelineCoordinator.cpp).
The update handler normally throttles updates to approximately 100 ms.
The world-loaded guard rejects the loading menu, main menu, and a player without
3D; a non-null player singleton alone is insufficient. Pausing selection menus
can still receive update ticks.

## State and invalidation

`StateManager` supplies player, target, world and resource-tracking snapshots.
`NeedMonitor` evaluates the continuous need vector independently of a ranking
run. `GatherState` reads the snapshots, commits the hysteretic `GameState`
buckets, and records the need-signature hash.

There are **two skip gates**:

1. `RunPipelineIfNeeded` requires a sensor change, page-dirty flag, or
   `NeedsForcedRun()`.
2. `CheckHashSkip` compares the game-state hash, need signature, raw-vital override
   zones, refresh-due bits and crosshair lock level (since 0.24.43 the held
   level, `Core::Lock::LockHold`: kept 5 s after the crosshair leaves a
   pickable lock, so the hold's end is a run). A page change, active fall,
   underwater state, workstation context, or forced run bypasses this comparison.

`NeedsForcedRun()` checks the previous fall/underwater latches, pending reason
hold, relevant learner-weight changes, changed need signature, and a due combat
upsert. Learner latches are cleared only at the inner gate's commit point.
Both skip paths refresh the attribution cache's timestamp; that does not mean
the cached candidates were recomputed.

Live grading changes mark the page dirty before the outer gate. Page selection
is resolved once for the run; a switch during allocation abandons that run so
locks, caches and display cannot publish different pages.

**Known gap:** `allyInCrosshair` and `allyDown` dirty the target sensor but are
absent from the inner signature. An isolated ally-aim transition can therefore
be skipped. See [audit A2](12-source-audit.md#a2-high-ally-gates-do-not-invalidate-the-inner-skip-gate).
Do not treat “sensor changed” as a guarantee of recomputation.

## Candidate generation and filtering

`CandidateGenerator` gathers spells, alchemy items, scrolls, weapons/staves,
ammo, soul gems, crafting apparel and torches. Ten source tags share seven
variant alternatives. Apparel is currently **crafting-only**, not all carried
armour.

`CandidateFilters` applies availability/equipped/full-vital checks, hard context
gates and active-buff checks in its type-specific visitor, followed by cooldown,
deduplication, greedy resist-potion selection, the least unlock that opens the
held lock (`unlock_overreach`, 0.24.43: the lowest reach of each kind is kept; a
staff without one cast's charge neither sets the lowest nor is dropped, 0.24.45)
and truncation. Effect predicates
come from `effect/Facets.h` and `core/CapFacets.h`.

Eligibility, held inventory, and the page actually shown are distinct sets.
The decision log includes held alternatives that never entered the candidate
pool. See [3-candidate-filtering.md](3-candidate-filtering.md).

## Item representation

`EffectCatalog` builds a static load-order catalog after keyword distribution,
starting at the first main menu. Form reads are sliced; mapping runs separately.
Late-created forms can be mapped on demand.

Since 0.24.30, `LiveValues` also reads effective spell/alchemy values and carried
weapon/armour values. Held effects are regraded against held/known populations;
weapon damage and armour rating retain load-order grading populations.
Since 0.24.34 the player's vital restores grade the rate (heal per second;
instant heals all at once), with the totals and `rate_per_magicka` in their
own columns.
Lookups prefer published live entries over static entries. Tempered or
player-enchanted stacks can have instance-specific caps.

The ranking combines these caps with runtime cross-features: overshoot, charge,
stack count, launcher match, school fortification and coverage. Static catalog
coverage does not imply that an item is gathered or recommended.

**Ownership limitation:** live catalog entries are retired, not process-lifetime
objects. Decision contexts currently pin instance caps but can retain unowned
ordinary live caps. See [audit A1](12-source-audit.md#a1-high-decision-contexts-can-outlive-live-catalog-entries).

## Ranking

With a usable bootstrap, `RankOnChoice` ranks filtered candidates on the choice
model's mean, including negative scores:

```text
v_j = sum_k n_k theta[k,j] + sum_f recent_f theta_recent[f,j]
mu_i = sum_j v_j a_ij + b_i + theta_covered covered_i + feature terms
```

Presence-plus-strength models add the corresponding strength block.
A scoped need (`core/NeedScope.h`, needs.csv `scope`: `lock_in_crosshair`
since 0.24.43, `weapon_charge_deficit` since 0.24.46) reads θ only on its
obvious-pair columns; the rest of its row stays in the model, unread by the
score, the explanation and the update.
`core/ChoiceScore.h` defines the arithmetic; `core/ChoiceLive.h` applies it to
the ranking rows. The live pass also applies the summon upgrade/coverage logic
and produces posterior beliefs for allocation.

Three execution modes must be distinguished:

| Mode | What ranks | Legacy work |
|---|---|---|
| Default: engine B, `bLegacyLearnFeature=0`, `bShadowLegacy=1` | Choice score without the D2 learning feature | Engine A's feature, scores and stateless pages are logged in shadow |
| Engine A, `bLegacyLearnFeature=1` | Choice score including the D2 feature | Legacy pass supplies `ln learn mult` and `util missing` |
| Missing/invalid bootstrap | Legacy utility fallback | Legacy scoring supplies the ranking |

The legacy context/utility floors do **not** remove candidates from the live
choice ranking. They determine the D2 feature's availability, or the fallback
ranking. `PriorCalculator`, `FeatureBanditLearner`, context weights and the old
multipliers belong to that legacy path.

## Allocation, stability and display

`AllocateAndLock` evaluates urgent overrides (since 0.24.37 also a heal for a
badly hurt follower on the health key, in a fight) and allocates the resolved
page. Slot classes read catalog facets; class caps constrain duplication. A
dedicated wildcard key uses relevance and posterior uncertainty. The slot hold
uses the Bayesian challenger rule, with combat stability/upsert rules (0.24.41:
the most wanted challenger first; 0.24.42: one answer per page in a fight),
Remembrance and home keys. See [5-slots.md](5-slots.md) for the detailed policies.

`ShadowLegacyPages` computes memoryless comparison pages for telemetry; it does
not replace the live page. `DeriveDisplayLabels` derives explanations from the
ranked rows and applies the display reason hold. `UpdateCaches` publishes the
attribution data, and `PushDisplay` fans assignments out to the fixed Intuition
and Wheeler backends.

`IDisplayBackend` is an internal push interface. The public recommendation
server in [10-client-api.md](10-client-api.md) remains a proposal.

## Selection feedback and persistence

Selections from Huginn keys, Wheeler and external player input enter
`SelectionTracker`. Equips/consumption are confirmed before a decision reaches
the learner. `SelectionLogV3` captures the need vector, shown and held rows,
caps, features and filter reasons, with menu-open contexts and need episodes.

`ChoiceLearner::OnPick` constructs choice alternatives and trains:

- need × effect weights (and strength weights when present);
- recent-family weights;
- the coverage weight;
- per-FormID item bias.

Co-picks use sequential choice-set removal. Owned rows (0.24.33,
`kOwnedColumns`): a heal for someone else's share of a pick's evidence moves
only `ally_injured`'s weights. Opportunity counting grows
need-related variances. Format v1's κ, feature weights, bias block and outside
option have no trainable precision and stay fixed. `nothing` outcomes are
logged but are not trained by the live `OnPick` path.

Choice state persists through THTA, BIAS and DISC cosave records; BNDW remains
for the legacy learner. The bootstrap supplies the starting model.
See [9-bootstrap-format.md](9-bootstrap-format.md) and
[9-selection-log-v3.md](9-selection-log-v3.md).

**Known limitations:** selection attribution loses the selected stack UID, and
shared-FormID bias precision is overcounted when multiple stacks are alternatives.
The [source audit](12-source-audit.md) gives evidence and reproductions.

## Verification boundaries

Host tests cover the pure model, filtering predicates, allocation math and log
encoding. They do not prove game-thread lifetime safety or that both pipeline
gates wake for every sensor transition. Use quiet-scene integration checks for
invalidation, and retained-context tests for catalog ownership.
