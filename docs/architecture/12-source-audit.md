# Architecture/source audit — v0.24.32

**Date:** 2026-11-18  
**Baseline:** working-tree source, `CMakeLists.txt` version 0.24.32.  
**Scope:** architecture documentation against the recommendation, state,
catalog, selection and learning implementations.

The most important defects are a **live-catalog lifetime contract that no
longer matches decision contexts**, and **new ally predicates omitted from
pipeline invalidation**. A focused C++ reproduction also confirms that the
shared-item bias becomes more certain from a choice that provides no
information about that bias.

This audit updates documentation and reports source defects. Source line
numbers below refer to the audited version. “Source-confirmed” means the
producer/consumer mismatch is demonstrable in code; it does not claim an
observed Skyrim crash or a measured gameplay frequency.

## Findings

The status column and the **Status (v0.24.48)** lines were added on
2026-12-01 against `b83b4f86` (v0.24.48); they cite current line numbers. The
evidence under each finding keeps the audited version's.

| ID | Priority | Finding | Verification | Status at v0.24.48 (2026-12-01) |
|---|---|---|---|---|
| A1 | High | Decision contexts can retain freed live-cap pointers | Source-confirmed ownership mismatch; no runtime crash reproduction | Open: ordinary rows still hold raw `cap` pointers; retirement unchanged |
| A2 | High | Ally gate changes can be swallowed by the inner skip gate | Source-confirmed omitted dependency; quiet-scene game check pending | Open: inner gate still compares no ally fact |
| A3 | Medium | Shared-FormID bias precision is overcounted | Reproduced against current C++ headers | Open: b's precision still summed per row, online and in the exporter |
| A4 | Medium | Chosen-row attribution loses stack identity | Source-confirmed; gameplay incidence unmeasured | Open: `Select` and `ResolveChosen` still FormID-only |
| A5 | Medium | All-carried-armour candidate decision remains unimplemented | Source/design mismatch | Partly (0.24.64): skill gear is a candidate with its skill in hand; other armour is still kept out |
| A6 | Low | Ally-aim drops are counted as active-buff drops | Direct switch inspection | Open: no `no_ally_aimed` case; still falls to `default` |

### A1. High: decision contexts can outlive live catalog entries

**Status (v0.24.48):** Open. `src/learning/`, `core/DecisionLog.h` and the
catalog's ownership code are unchanged since the audit (0.24.34 and 0.24.45
added only the `restoreSeconds` and `chargeCost` fields to `CatalogEntry`).
`Find` still returns `FindHeld`'s raw pointer (`EffectCatalog.cpp:376–387`);
`RetireLocked` still frees past two generations and `kRetireAfter` = 60 s
(`EffectCatalog.cpp:467–475`, `EffectCatalog.h:332–339`);
`SelectionLogV3.cpp:481`, `735` and `859` set `r.cap = &entry->cap` with no
`capOwner`, which only instance rows get (`693–694`, `705–706`);
`DecisionLog.h:179–181` unchanged.

**Evidence**

- [`EffectCatalog.cpp:374–385`](../../src/effect/EffectCatalog.cpp#L374):
  `Find` prefers `FindHeld`, returning a raw pointer after releasing the shared
  lock.
- [`EffectCatalog.cpp:465–506`](../../src/effect/EffectCatalog.cpp#L465):
  publication replaces the owning generation. Retirement frees an old generation
  when more than two are retired and the oldest has aged at least 60 seconds
  (`EffectCatalog.h:300–334`).
- [`SelectionLogV3.cpp:479–481`](../../src/learning/SelectionLogV3.cpp#L479),
  [`679–706`](../../src/learning/SelectionLogV3.cpp#L679) and
  [`857–859`](../../src/learning/SelectionLogV3.cpp#L857) store raw cap pointers.
  Only instance rows acquire `capOwner`; ordinary live entries are not pinned.
- Menu visits retain a context (`SelectionLogV3.cpp:582–590`); need episodes,
  pending picks and the asynchronous writer also retain contexts. The writer's
  queue limit of 1,024 records is not a maximum age.
- [`ChoiceLearner.cpp:493–495,537`](../../src/learning/ChoiceLearner.cpp#L493)
  dereferences row caps later; the writer encodes them later too
  (`SelectionLogV3.cpp:1143`). `core/DecisionLog.h:178–181` still assumes ordinary
  caps have process lifetime.

**Failure condition:** retain a context from generation G; publish enough later
generations and retire G after its grace period; then learn from or first encode
that context. Forcing a fresh pipeline run does not replace an already retained
menu/episode context. A long menu alone is not sufficient: actual catalog
publication/retirement must also occur.

**Impact:** use-after-free, potentially a crash or corrupted effect evidence.
The retirement lock protects publication, not the lifetime of returned pointers.

**Fix direction:** return an owning immutable entry/generation handle, or copy
caps into the context at capture. Cover ordinary eligible rows, held rows and
added-at-pick rows, as well as the held-cache entry pointers. Increasing the
60-second grace period does not establish ownership.

**Regression check:** retain a context, retire its generation under an injected
clock, then learn/encode under ASan or an ownership-instrumented test. Verify
both instance and non-instance rows.

### A2. High: ally gates do not invalidate the inner skip gate

**Status (v0.24.48):** Open. The digest still carries both facts
(`StateManager_Targets.cpp:1113–1114`) and the filter still reads them
(`CandidateFilters.cpp:62–65`), but `CheckHashSkip`'s `signatureChanged`
(`PipelineCoordinator.cpp:290–293`) compares only the need signature, override
signature, refresh bits and lock level, and `NeedsForcedRun`
(`PipelineCoordinator.h:306–310`) has no ally term. `GameState.h` is unchanged
(`GetHash` at 194). The override signature 0.24.37's follower-heal override sits
beside is still the player's vitals only (`PipelineCoordinator.cpp:262`), and
that override is evaluated after the gate, so it does not close the gap.

**Evidence**

- [`StateManager_Targets.cpp:1095–1096`](../../src/state/StateManager_Targets.cpp#L1095)
  includes `allyInCrosshair` and `allyDown` in the target dirty digest.
- [`CandidateFilters.cpp:61–64`](../../src/candidate/CandidateFilters.cpp#L61)
  reads those facts for `no_follower` and `no_ally_aimed`.
- [`PipelineCoordinator.cpp:285–291`](../../src/pipeline/PipelineCoordinator.cpp#L285)
  compares needs, override zones, refresh bits, lock level and the game hash;
  neither ally fact is included.
- [`PipelineCoordinator.h:305–308`](../../src/pipeline/PipelineCoordinator.h#L305)
  has no ally transition in `NeedsForcedRun`.
  [`GameState.h:194–206`](../../src/state/GameState.h#L194) does not hash ally
  aim or friendly-primary identity.

**Reproduction conditions:** stand near a healthy follower, with steady needs,
no active forced-run latch and a known support spell. Look onto the follower,
then away for longer than the four-second aim hold. Keep combat, sneaking,
equipment and other hashed facts stable. The sensor can report a change and
open the outer gate while the inner gate skips. The support spell need not
appear/disappear until an unrelated invalidation.

`allyDown` has the same missing explicit dependency. An injury transition can
be masked by an accompanying need-signature change, so aim is the cleaner
integration reproduction.

**Impact:** a correct filter predicate is not rerun when its input changes.
Gameplay with changing combat needs can conceal this.

**Fix direction:** make eligibility facts part of one committed invalidation
signature. The sensor already wakes the outer gate for ally changes; the inner
comparison must acknowledge them too. If the signature also contains timed
facts that do not dirty a sensor, expose those through `NeedsForcedRun`.

**Regression check:** run both gates on otherwise identical snapshots whose
ally-aim fact differs. Include hold expiry and injured-ally transitions; testing
`NotAtAlly` alone cannot detect this bug.

### A3. Medium: shared-item bias precision is overcounted

**Status (v0.24.48):** Open. 0.24.33–0.24.43 reworked θ's update (owned rows,
need scope) but left b's block as it was: `ChoiceUpdate.h:373–384` still adds
`p * (1.0 - p)` per row into the form's `BMove` (header formula at `18–20`),
and `tools/fit/export.py:118–125` `item_precision` still bincounts
`Pr * (1 - Pr)` per row.

[`ChoiceUpdate.h:264–274`](../../src/core/ChoiceUpdate.h#L264) groups bias
updates by FormID but sums `p_i * (1 - p_i)` over each stack.
[`tools/fit/export.py:120–127`](../../tools/fit/export.py#L120) uses the same
per-row calculation for exported item precision.

For one bias shared by all stacks of form f, let `q = sum_i p_i` over those
stacks. Its indicator feature is 1 for every such stack, so:

```text
gradient = 1[chosen form = f] - q
precision increment = Var_p(1[form = f]) = q * (1 - q)
```

The implementation's increment exceeds this by
`2 * sum_{i<j, same form} p_i p_j`. This is an error within one shared
parameter's diagonal curvature, not merely the choice to omit covariance
between different model parameters.

**Executed reproduction** (MSVC C++20, current `src/` headers; nonzero exit on
the mismatch):

```cpp
#include "core/ChoiceUpdate.h"
#include <iostream>

int main()
{
    namespace C = Huginn::Core::Choice;
    C::Model model;             // no outside option
    C::Tick tick{};
    std::vector<C::Member> rows(2);
    rows[0].form = rows[1].form = 0x123;
    const auto result = C::Update(model, tick, rows, 0);
    std::cout << result.P[0] << ',' << result.P[1] << ' '
              << result.b[0].grad << ' ' << result.b[0].dPrec;
    return result.b[0].dPrec != 0.0;
}
```

**Actual:** `P=0.5,0.5`, gradient `0`, precision increment `0.5`.  
**Expected:** precision increment `0`, because adding the same bias to every
alternative cannot change either choice probability.

**Impact:** duplicate stacks make the shared bias overconfident, reducing future
learning steps and distorting uncertainty used by recommendations. Agreement
between online code and the exporter is not an independent correctness check.

**Fix direction:** aggregate probability by FormID before calculating curvature
in both implementations. Test a same-form-only set and a mixed-form set against
finite differences of the likelihood, with and without an outside option.

### A4. Medium: selection attribution loses stack identity

**Status (v0.24.48):** Open. `src/learning/` is unchanged since the audit:
`SelectionTracker.h:62` `Select(RE::FormID formID, ...)`, `EquipEvent`
(`EquipEvent.h:67`) still has no unique ID, and `ResolveChosen`
(`SelectionLogV3.cpp:834–852`) still matches on `form` alone.

[`SelectionTracker.h`](../../src/learning/SelectionTracker.h) accepts FormID
at `Select`; [`EquipEvent.h`](../../src/learning/EquipEvent.h) carries no
selected unique ID. Meanwhile decision rows carry `form` and `uid`, and caps
can describe different enchantments or tempering.

[`SelectionLogV3.cpp:834–852`](../../src/learning/SelectionLogV3.cpp#L834)
resolves a chosen row only by FormID: first shown match for key/wheel, first
eligible match for menu, otherwise the first matching row. It never compares
the selected stack's UID.
[`ChoiceLearner.cpp:482–537`](../../src/learning/ChoiceLearner.cpp#L482)
then uses that row for recent effects, co-pick removal and model attributes.

**Reproduction conditions:** hold two differently enchanted/tempered instances
of one base item. Select the instance that is not the resolver's first preferred
match, especially through a menu. The log may name the correct base form while
its chosen cap and UID describe the other instance.

**Impact:** θ/recent learning can reward the wrong effects, and co-pick removal
can remove the wrong stack. This is already noted as a logging limitation in
doc 9; once the live learner consumes those rows, its impact is wider than
logging.

**Fix direction:** carry the selected stack identity through press, pending
selection, confirmation and decision construction wherever the input supplies
it. For ambiguous external events, represent uncertainty explicitly rather
than treating the first matching instance as observed. Test two same-form
instances with disjoint effect caps.

### A5. Medium: all-armour candidates were decided but not implemented

**Status (v0.24.48):** Open. `src/apparel/` is unchanged since the audit:
`ApparelRegistry.cpp:55` still rejects `!data.IsCraftRelevant()`, the scope
guard comment is at `ApparelClassifier.h:13–22`, and the hard gate still
returns `no_workstation` for apparel (`CandidateFilters.cpp:72–74`). The
implementation map's Decisions entry is still checked as decided.

**Since 0.24.64:** armour that fortifies a skill the player can hold is a
candidate while that skill is in hand, and what it took off is offered back
([candidate filtering](3-candidate-filtering.md)). Resist, carry-weight and
plain armour are still kept out.

The [implementation map](9-implementation-map.md), Phase 1 and Decisions,
records all carried armour as candidates. Its R2 notes deferred that expansion.

[`ApparelRegistry.cpp:54–88`](../../src/apparel/ApparelRegistry.cpp#L54)
still rejects `!IsCraftRelevant()`.
[`ApparelClassifier.h:13–20`](../../src/apparel/ApparelClassifier.h#L13)
explicitly describes this scope guard.
[`CandidateFilters.cpp:71–73`](../../src/candidate/CandidateFilters.cpp#L71)
then requires a matching workstation for apparel.

**Impact:** combat/resist/carry-weight gear can exist in the effect catalog and
held decision-log rows while never being a recommendation candidate. Expanding
the log did not fulfill the candidate-pool decision.

**Fix direction:** either implement the decided broader registry and replace the
blanket workstation gate with a crafting-specific policy, or explicitly revise
the product decision. Simply broadening the classifier leaves the second gate
in place. The shared crafting-skill helper also affects potion classification;
check that dependency when changing it.

### A6. Low: ally-aim drops are counted as active-buff drops

**Status (v0.24.48):** Open. `HardGate` still returns `R::no_ally_aimed`
(`CandidateFilters.cpp:64–65`); the switch (`445–500`) gained 0.24.43's unlock
handling under `equipped` but still has no `no_ally_aimed` case, so it reaches
`default` and `++stats.filteredByActiveBuff` (`497–498`). (0.24.43's new
`unlock_overreach` is counted separately, outside the switch.)

[`CandidateFilters.cpp:437–481`](../../src/candidate/CandidateFilters.cpp#L437)
has explicit hard-gate cases, including a separate `lock_out_of_reach` case,
but no `no_ally_aimed` case. It falls into `default` and increments
`filteredByActiveBuff`.

**Impact:** filter totals misdiagnose ally-aim exclusion as redundant buffs.
The per-row `fb` reason is still correct; this is not evidence that the buff
predicate itself ran.

**Fix direction:** add an explicit hard-gate case and deliberately choose its
hold behavior. Grouping it blindly with the existing cases would also change
whether it is set aside for Remembrance, so correcting the counter should not
accidentally alter that policy.

## Follow-ups requiring broader integration evidence

### F1. Invalidation covers fewer facts than ranking/filtering consume

`RecentTracker::ValuesFor` (`core/ChoiceScore.h:536–547`) decays recent-family
features with time, while `RankOnChoice` reads them only on a run
(`PipelineCoordinator.cpp:650`). `NeedsForcedRun` has no explicit recent-value
deadline. Buff/resist collections also contain facts beyond the refresh-bit
signature. Need changes, learner latches, page changes and combat upserts can
mask these omissions.

**Next check:** hold all current signatures stable and vary one consumed fact
at a time (recent expiry, a running resist entry, a buff flag). Establish the
desired reranking cadence before treating every continuously changing value
as requiring a full run.

### F2. Apparel reconciliation reports size change, not content change

`ApparelRegistry.cpp:153–169` returns `abs(afterCount - beforeCount)`.
`UpdateLoop.cpp:495–501` dirties the page only when that result is positive
**and** the reconcile was requested. Replacing one entry with another, changing
an enchantment or wear state without changing the count, or a periodic reconcile
alone does not raise this latch.

The local detection gap is certain; the visible delay depends on other
equipment/inventory events, workstation activity and live-grading invalidation.
Since 0.24.64 a requested reconcile dirties the page whatever it returns; a
periodic one still does not dirty it at all.
Reproduce a same-count replacement with those wakes controlled. A semantic
registry revision or content comparison is a better dirty signal than count
churn.

## Documentation corrections

- Replaced the pre-rewrite pipeline and candidate-filtering narratives with
  current execution paths.
- Corrected ten source tags / seven variant alternatives and crafting-apparel
  eligibility.
- Distinguished B live, A live/shadow and legacy fallback; old utility floors
  do not filter the usable-bootstrap choice ranking.
- Corrected sampled light versus fallback estimates and documented both skip
  gates and the ally omission.
- Distinguished static/load-order grading from live held grading.
- Corrected online learning scope: need, recent, coverage and item-bias weights
  learn; κ, feature weights, bias block and outside option remain fixed in
  format v1; `nothing` is logged but not trained.
- Corrected the decision log's shallow-copy/ownership description.
- Labelled implementation-map and sequence proposals as dated history with
  implemented portions, rather than “nothing built.”

The state, slot and UI deep dives still contain versioned historical sections.
This audit is not a claim that every historical source line reference has been
revalidated. The public client API remains a proposal, not the current backend
interface.

## What went wrong across the changes

The recurring problem is that a producer's contract changed without updating
all its consumers:

- Static caps became replaceable live caps, but retained contexts still assume
  process lifetime.
- Filters gained new inputs, but the recomputation signature did not gain those
  dependencies.
- Rows became stack-specific, but the selection event remained FormID-only.
- Multiple stack rows share one bias parameter, but its curvature is still
  accumulated as if the parameters were independent.

Prioritize ownership (A1), then end-to-end invalidation (A2), then identity and
shared-parameter learning (A4/A3). Extend tests at those boundaries: more tests
of individual predicates or matching the exporter to itself will not cover
the mismatches.

## Checks performed

- Rebuilt `huginn_core_tests` from the current source with
  `cmake --build build --config Debug --target huginn_core_tests --parallel 4`.
  Core purity and standalone-header compilation passed.
- `ctest -C Debug --test-dir build --output-on-failure`: **3/3 passed**
  (`huginn_core_tests`, `replay_v3_roundtrip`, `shadow_compare`).
- The first attempt used an old executable: five fixture mismatches, followed
  by the command's 120-second timeout. Rebuilding resolved those mismatches;
  they are not reported as current-source defects.
- Focused shared-bias reproduction: **confirmed mismatch**, exit 1 as intended.
- `python -I tools/prune/r8_check.py`: **passed**.
- `python -I tools/prune/test_r8_check.py`: **129/129 mutation probes caught**.
  The initial 120-second command limit was insufficient; the completed rerun
  used a longer timeout.
- Local Markdown targets and heading anchors: **168 checked**, all resolved
  across the 11 edited/new documentation files. Scoped `git diff --check`
  passed; the root README's pre-existing trailing whitespace is outside these
  edits.
- No Skyrim runtime reproduction was performed. In particular, A1/A2 are
  source-backed findings, not observed crash/gameplay reports.

The suite passing does not contradict A1–A4: retained game-layer catalog
ownership, end-to-end gate invalidation and stack attribution are not established
by the pure predicate/model tests, and the bias counterexample is not covered
by the existing passing suite.
