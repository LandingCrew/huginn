# CLAUDE.md

This file provides guidance to Claude Code when working with code in this repository.

## Project Overview

Huginn is an SKSE plugin for Skyrim — a **contextual quick-access system** that surfaces the right spell, potion, weapon, or item exactly when you need it.

> **Core Principle:** Only recommend based on information the player already has or could easily perceive. This is a convenience tool, not a cheat tool.

## Build Commands

```sh
cmake --preset vs2022-windows && cmake --build build --config Debug
```

**Prerequisites:** Visual Studio 2022 (v143), CMake 3.25+, vcpkg (`VCPKG_ROOT`), CommonLibSSE-NG v3.7.0 (`CommonLibSSEPath_NG`), `CompiledPluginsPath` set to your SKSE plugins output directory.

**Warnings:** Huginn's own targets (the plugin, `huginn_core_tests`, `huginn_effect_report`) build at `/W4 /WX`, set in `cmake/HuginnWarnings.cmake`; CommonLib and Tracy are added as SYSTEM and stay at `/W0`. Configure with `-DHUGINN_WARNINGS_AS_ERRORS=OFF` to keep the warnings without failing the build.

**Clean build:** Delete `build/`, then reconfigure and rebuild.

CMakeLists.txt uses `GLOB_RECURSE` — new source files are picked up at configure time (no need to edit CMakeLists).

## Architecture Pipeline

```
Game (SKSE) → StateManager (11 polls) → 6 state types ──→ need vector n (NeedMonitor, [Needs] curves)
                                                        ↓
Registries → Candidates → Filters (facets of cap(i)) → Choice score μ → Slot allocation → Widget / Wheeler
                              ↑ effect catalog: cap(i) per item ↑      (classes from facets, challenger hold, wildcard key)
```

**The score** (doc 9; [docs/architecture/9-implementation-map.md](docs/architecture/9-implementation-map.md) Phases 6-10):
```
μ(item) = c + Σ_j v_j · a_j(item) + b(item) + θ_covered · covered(item)
          v_j = Σ_k n_k θ[k][j] + Σ_f recent_f θ_f[j]      (n = the need vector, a = cap(i) + runtime cross-features)
          c   = the bootstrap's `util missing` weight, the same on every row (Model::rowConst, 0.24.57)
```
The runtime cross-features (`core/CrossFeatures.h`, inputs `effect/CrossFeatures.cpp`) add to a_j of the effects.csv column of their name: `overshoot_*`, `weapon_charge`, `stack_count`, `ammo_matches_launcher`, `school_fortified`, and `skill_matches_hand` (0.24.65: 1 for a potion or food whose fortify-skill / unarmed column matches a hand's loadout need, max over both hands; staves and quarterstaffs match nothing, nor a narcotic (0.24.66: the Skoomas fortify the weapon skills); read off the need vector, so the selection log's `x` and the offline fit's `tools/fit/synth.py` agree; no obvious pair, so its θ starts at 0 under a bootstrap that lacks the column and learns online, keyed by name in THTA). Every candidate that passes the filters is ranked on μ (`ScoredCandidate::score`), any sign. θ (need × effect column), b (per item) and `recent_<family>` start from `Huginn_Bootstrap.json` and learn online; `theta_covered` starts from the scoring prior and also learns. A scoped need (needs.csv `scope`, `core/NeedScope.h`: `lock_in_crosshair` since 0.24.43, `weapon_charge_deficit` since 0.24.46) reads only its obvious pairs' columns, in the score, the explanation and the update; the offline fit applies the same mask (0.24.44). The hand needs (needs.csv `scope` `hand`: `hands_empty` and the `loadout_*` needs, 0.24.69) reach no narcotic in any column: a narcotic's row reads the tick's sums without them (`Tick` vN / WN, `core/ChoiceScore.h`), and the update, the explanation, the challenger rule's gap and the fit (`fitlib.hand_needs`) do the same. While a teammate is hurt, a pick's evidence about a heal for someone else moves `ally_injured`'s weights only (owned rows, `core/ChoiceUpdate.h` `kOwnedColumns`, 0.24.33). Format v1 keeps κ (the menu cost), feature weights, the bias block and outside option u0 fixed because it supplies no trainable precision for them. `nothing` outcomes are logged but not trained by `ChoiceLearner::OnPick`. Co-picks use sequential choice sets. The slot hold keeps a key unless a challenger beats it by more than their joint uncertainty (R9, `core/ChallengerRule.h`); one wildcard key per page is drawn by relevance × sd (R10).

**The old engine (D2) retired in 0.24.57** (the user's call, Release 3 option C). R6 chose D2 (the model plus the old learner's learning score, `ln learn mult`, on the rows the old floors kept), but from 0.24.17 the live engine was B, the same model without it (`ln learn mult` 0 and `util missing` 1 on every row), with D2 in shadow. 0.24.57 deleted D2 and kept B bit for bit: `util missing`'s weight is now the row constant c every μ carries, read from the bootstrap (`core/Bootstrap.cpp`; the old engine's other row features are read as retired, their weights dropped), and `tests/core/EngineBPinTests.cpp` pins μ, the outside option u0 and the update to values taken from the code before the change. Gone with it: the old learner (FeatureBanditLearner, UsageMemory, PriorCalculator, CorrelationBooster, PotionDiscriminator), the context rules and `[ContextWeights]` (fDarkLightLevel moved to `[Candidates]`), the legacy module and its shadow (`tools/shadow/`), the BNDW cosave record (an old save's is skipped with one info line), the selection log v2 (`Huginn_Selections.jsonl`), the v3 rows' old-engine columns (the log is v4), `hg weights` / `hg dump weights`, the switches `bLegacyLearnFeature` / `bShadowLegacy`, the FALLBACK ranking (a missing or invalid `Huginn_Bootstrap.json` logs an error and the copy compiled into the DLL is read instead, `cmake/EmbedBootstrap.cmake`), and the classifiers' tags and `Huginn_Overrides.ini`. `python -I tools/prune/r8_check.py` must pass (PRUNED: every removed name, in code and comments, and every removed INI key in the shipped INI and the dMenu JSON; LEGACY: only the R7 bridge, utility → rank score, in the slot harness; CLASSIFIER: the classifiers' surviving names only in their own files) and every mutation probe in `tools/prune/test_r8_check.py` must fail it.

**The live engine reads items through the effect catalog** (R11): `EffectCatalog` maps every form in the load order to cap(i) (`core/EffectColumns.h`, the columns of `docs/architecture/9-data/effects.csv`); `core/CapFacets.h` answers the yes/no questions the slot classes, the candidate filters, the override finders, the explanation label and the widget's styling ask ("restores health?", "for someone else?", "a poison?"), through `effect/Facets.h`. The classifiers survive only as readers of live fields (a spell's school, cost, range; an item's form kind, `ItemType`, which routes it to its candidate source and splits off soul gems; a scroll's school and magnitude).

**Key architectural separation:**
- `ChoiceLearner`: θ, b, recent, the bootstrap, the online update, the discovery boost (what the character has held, and what it newly gained: b's variance × m(age) in the wildcard draw only, `core/DiscoveryBoost.h`), the cosave records THTA / BIAS / DISC (`core/ChoiceScore.h`, `core/ChoiceLive.h`, `core/ChoiceUpdate.h`)
- `PipelineCoordinator`: one tick: generate, filter, rank (`RankOnChoice`), allocate, lock, display, log (v4 rows)
- `EffectCatalog` + `core/CapFacets.h`: what an item is and does (cap(i), facets); `NeedMonitor` + `core/NeedEvaluator.h`: what the situation needs (n)
- `UtilityScorer`: the sort, the magicka / stamina envelopes, `[Recs]`; no old-engine code

See [docs/README.md](docs/README.md) for the full system design.

## Key Directories

| Directory | Purpose |
|-----------|---------|
| `src/state/` | StateManager + 11 poll methods, 6 state types |
| `src/needs/` | NeedMonitor (the need vector every tick), the snapshot builder (`hg needs`), [Needs] settings, the R3 capture |
| `src/effect/` | EffectReader (forms -> records), EffectCatalog (cap(i) per item, built when the main menu first opens; the override files, R11; live entries, 0.24.30), Facets (the live engine's questions of a candidate, R11), CrossFeatures, `hg dump all` (every build since R11); LiveValues + SpellPower (0.24.30: the spells the player knows and the potions and food they carry, read as they would cast or take them now -- perk entry points, Fortify <School> -- and their weapons' and armour's tempering (the inventory's damage and rating with the skill and type-wide perks divided out, since those grade within a type); on the main thread after a load, when level, perk points, magic skills, power modifiers or the spells known change, and in a quiet sweep every 3 s; re-graded into live catalog entries every lookup prefers; `[LiveValues]` lines, with a self-check against a running effect) |
| `src/candidate/` | Candidate generation and the filters (hard gates, full vitals, active buffs, resists, summon limit; from the candidate's facets since R11) |
| `src/learning/` | ChoiceLearner (the model), ChoiceShadow, UtilityScorer (sort, envelopes, [Recs]), WildcardManager, the selection log (the v4 rows the learner trains on, `SelectionLogV3*`; the readable `[Selection]` line), the equip event bus and its one subscriber (the choice learner); the outside picks (ExternalEquipListener: TESEquipEvent; MenuPoisonTracker: a poison applied from a menu, which fires none, 0.24.63) |
| `src/spell/`, `src/learning/item/`, `src/weapon/`, `src/scroll/`, `src/apparel/` | Registries (what the player carries and knows) and the classifiers, which since 0.24.57 read only live fields (school, cost, range, magnitude, the item's form kind `ItemType`; armour: the skills it fortifies, off the effect catalog, 0.24.64); their tags retired with D2 (`r8_check` CLASSIFIER) |
| `src/slot/` | Slot allocation, the hold and the challenger rule, Remembrance, the class cap, slot classes (`SlotClassifier`: core/CapFacets.h over the catalog, R11) |
| `src/context/` | ContextFacts (the facts the hard gates and the skip gate read); ReasonHold (the label's hold) |
| `src/display/` | The display backends (Intuition widget, Wheeler) and the explanation label |
| `src/ui/` | IntuitionMenu (Scaleform), ImGui debug widgets (Character and Environment since 0.24.40, split from the state window; ProbeOverlay: the drop / edge probe drawn in the world, `[Debug] bDrawEnvProbe`, debug builds) |
| `src/swf/` | ActionScript 2.0 widget source (`Intuition.as`) |
| `src/wheeler/` | Wheeler mod integration (v1/v2 API) |
| `src/console/` | In-game console commands (`hg`) |
| `src/override/` | Override system (urgent restores, the follower heal (CriticalAllyHealth, 0.24.37: a heal-for-others spell on the health key when a teammate in reach is badly hurt in a fight), cures, ammo, waterbreathing, soul gems); its finders read the catalog's facets since R11 |
| `src/persist/` | Cosave: HCID (character, learning clock; `CharacterRecord`, the decision in `core/LearningClock`, 0.24.22), THTA / BIAS / DISC (the choice learner's θ by stable key, b per item, the discovery boost's seen and boosted forms; `ChoiceSerializer`, codec in `core/ChoiceCosave`); an old save's BNDW (the retired old learner) is skipped (0.24.57) |
| `src/telemetry/` | The `[Soak]` heartbeat (goals, churn, rates, θ drift since R11) and the slot-change causes |
| `src/settings/` | SettingsReloader (dMenu hot-reload, Reset to Defaults); ShippedDefaults + IniOverlay: every settings INI is read over the shipped file compiled into the DLL (`cmake/EmbedShipped.cmake`), so `configs/Huginn.ini` and the dMenu descriptor are the defaults (0.24.10) |
| `src/core/` | Pure, host-tested code (`huginn_core_tests`, `src/core/README.md`): the effect mapper (EffectColumns, EffectRecords, EffectRules, EffectConditions, EffectMapper, CrossFeatures), the override files (OverrideFiles, R11) and the facets (CapFacets, with the slot classes' rules; SlotClassification moved here, R11); the need vector and its sensors (NeedEvaluator, NeedIds, NeedScope (the scoped needs, 0.24.43), NeedSnapshot, NeedSnapshotIO, NeedSensorMath, ResponseCurve, DropAhead, EdgeApproach, WaterSelfCheck, FallTracker, BenchKind, WeaponLoadout, HandCharge (the hand's charge, not read empty right after an equip, 0.24.47; WeaponRegistry too, 0.24.48), AllyHeal (the follower heal's teammate, 0.24.37), ProbeDebug (the probe overlay's colours, 0.24.40)); the model (MiniJson, Bootstrap, ObviousPairs, Sha256, ChoiceScore, ChoiceUpdate, ChoiceLive, ChoiceBeliefs, ChoiceCosave, Battery; ThetaDrift, R11; DiscoveryBoost, 0.24.14; LearningClock (the shared learning clock, its tick table and the load's keep-or-replace decision), 0.24.22); the slot math (SlotAllocCore, SlotClassCapMath, EffectRepeat (the effect repeat discount's cluster key from cap(i), 0.24.61), SlotScoreMath, SlotSnapshotIO, ChallengerRule, WildcardPick, WildcardGate, SlotAllocStateless (the memoryless page, the combat upsert's input), CombatUpsert (the combat upsert planner: the most wanted first, the big lead that skips the page's spacing, 0.24.41; one answer per page, 0.24.42)); the logs (DecisionLog, v4 since 0.24.57, NeedEpisodes and the lap clock's stick-deadzone and menu-flag holds (LapHoldInputs, 0.23.55 on engine-rewrite), ReachLog); Coverage, FilterReason, HardGates, SkillGear and GearPutBack (armour offered while a skill it fortifies is in hand, and what it took off offered back; 0.24.64), LockReach (an unlock item's reach against the lock in the crosshair, 0.24.29; the least of each kind that opens it, `unlock_overreach`, and the 5 s LockHold, 0.24.43; a staff without one cast's charge left out, 0.24.45), RefreshPass, CombatOnset; ActorTypeClassifier, TargetType, TargetFamilies; MiniRegex, SlicedWalk, RingBuffer, SignatureDedup; DMenuDefaults (the dMenu descriptor's defaults, 0.24.10); HandEquipGate (a slot key's equip waits for the cast to be released, never interrupts it, drops after 3 s; 0.24.26); SelectionGate (a selection held undecided while its equip waits, 0.24.26); WeaponCoat (the weapon a poison goes on and its coat: the weapon_poisoned filter drops every other poison while it has charges, 0.24.71) |

## Configuration

**Compile-time constants**: `src/Config.h` (intervals, target limits, the repeat-pick window)

**INI settings**: `Data/SKSE/Plugins/Huginn.ini`, read over the shipped `configs/Huginn.ini` (compiled in): a key the player's file leaves out reads the shipped value, and dMenu's Reset to Defaults writes the shipped file back (the old one kept as `Huginn.ini.<YYYYMMDD-HHMMSS>.bak`):
- `[Scoring]`: `fCoveredPrior`, `fRefreshPriorSec` (the active-buff filters' refresh window), `bHoldConditionRegradesInCombat` (0.24.30, default on, hot-reloadable: in a fight, a held grading due to a perk condition flipping or an item picked up or used up waits until the fight ends; a level, perk, magic skill, Fortify or spell learned grades at once); the old engine's keys and its two switches retired in 0.24.57
- `[Learning]`: `sBootstrapBias` (b's seed from the bootstrap), `fThetaProcessNoise`, the memory life (ChoiceLearner's b battery), the discovery boost (`bDiscoveryBoost`, `fDiscoveryBoostVarMult`, `fDiscoveryBoostHalfLifeSec`; hot-reloadable), and `bWeightBounds` (0.24.65, default on, hot-reloadable: the fit's `tools/fit/bounds.csv`, generated into `core/WeightBoundRules.h` by `tools/fit/make_weight_bounds.py --check`; the fortify family columns pinned at 0, buff weights never below 0, on the theta rows only (never a `recent_<family>` row); the bootstrap and a THTA are clamped once on load, a pinned weight's variance set to the fit's dense prior (`FitPrior::kSigmaDense`, generated from fitlib), the update holds / projects, `core/WeightBounds.h`)
- `[Favorites]`: the favourites mode (Boost / Suppress) and `fFavoriteLifeMult`
- `[Needs]`: one response curve per need (`<need> = <kind> <p1> <p2>`; defaults from `docs/architecture/9-data/needs.csv`, `tools/needs/make_need_ids.py`); a curve the bootstrap carries (encumbrance) overrides its line
- `[Wildcards]`, `[SlotLocker]` (the hold, the challenger rule, the class cap, the effect repeat discount (0.24.61: on Regular keys the leader of each kind and primary (costliest) effect at full score, each further one x `fEffectRepeatDiscount`; the lead remembered per page and changing hands only past `fChallengerMargin`; summons exempt; `core/EffectRepeat.h`), Remembrance, home keys, combat upserts): slot behaviour
- `[Wheeler]`: Wheeler integration; `[Subtexts]`: Wheeler's entry labels (v2 API)
- `[Keybindings]`: the slot keys and page keys (main INI since 0.19.0)
- `[Equip]` (0.24.26): `bRedrawAfterHandEquip` (default on, hot-reloadable): after a key equips a spell, scroll, weapon or staff while drawn (weapon state kDrawn) and with both casters idle, `DrawWeaponMagicHands(true)`, as Wheeler-Refined does. Not settings: a hand equip waits for a casting hand and goes when it is released, never interrupting the cast (`input/HandEquipGate`, `core/HandEquipGate.h`; still casting after 3 s drops the press; caster states 7-9 are waited on 250 ms; game clock; shields wait as left-hand items), and the slot keys are left to the game in a loading screen, the main menu, a pausing menu or a menu that takes the controls (favourites, dialogue)
- `[Candidates]`: uncastable spell policy, soul-gem recharge candidates, `fDarkLightLevel` (how dark counts as dark: the not_dark gate, which filters torches only, and the darkness need's curve centre, 1 - the level, since 0.24.58 (`core/DarkLevel.h`; a `[Needs] darkness` line that changes the curve wins, with a warning); hot-reloadable; in `[ContextWeights]` until 0.24.57, and a copy left there is ignored with a warning)
- `[Overrides]`: the urgent overrides' switches and thresholds (the follower heal's: `bEnableCriticalAllyHealth`, `fCriticalAllyHealthThreshold`, `fCriticalAllyHealthHysteresis`, `fCriticalAllyHealthMaxDistance`; 0.24.37)
- `[Pages]`, `[PageN]`, `[PageN.SlotM]`: multi-page slot layout (`sClassification` names a slot class; what it matches comes from cap(i), docs/architecture/5-slots.md)

**dMenu INI**: `Data/SKSE/Plugins/dmenu/customSettings/ini/Huginn.ini`, bound by `Data/SKSE/Plugins/dmenu/customSettings/Huginn.json`: `[Widget]` (Scaleform HUD position, alpha, scale, display mode) and `[Debug]`; read from the main Huginn.ini only when that file is absent (`GetDMenuIniPath`).

**Bootstrap**: `configs/Huginn_Bootstrap.json` (installed to `Data/SKSE/Plugins/`): the fit of the 2026-12-11 logs since 0.24.65 (`tools/fit/run_full.sh`, under `tools/fit/bounds.csv`: θ, κ, `recent_<family>`, b, the encumbrance curve; no row features, so the row constant c is 0; R6's fit, shipped until 0.24.64 with `util missing` 0.107469 as c, is frozen in `tests/core/fixtures/bootstrap/Huginn_Bootstrap_0.24.64.json` for the engine B and weight-bound pins; format: `docs/architecture/9-bootstrap-format.md`). The same file is compiled into the DLL (`cmake/EmbedBootstrap.cmake`, 0.24.57): a missing or invalid file on disk logs an error and the built-in copy is read (`hg status` names the source).

**Effect overrides** (R11, `core/OverrideFiles.h`): `Data/SKSE/Plugins/Huginn/EffectOverrides/*.ini` (mods' files, alphabetical), then the player's `Data/SKSE/Plugins/Huginn_EffectOverrides.ini` last: `[Overrides] <plugin>|<local FormID hex> = <effects.csv column>`, `[Huginn] iFormatVersion = 1`. They pin an effect's column in cap(i), so the score and the facets both see it. (`Huginn_Overrides.ini`, the old classifiers' type / tag corrections, retired with D2 in 0.24.57.)

## Console Commands

Registered as `Huginn` with short alias `hg` (in-game `~` console):

| Command | Description |
|---------|-------------|
| `hg refresh` | Force immediate recommendation update |
| `hg recs [N]` | Dump top-N to the log (default 10): μ, sd, the top three θ·n·cap terms, b; the header carries the run's outside option u0 (R11) |
| `hg needs` | Print the live need vector: non-zero needs, value, curve input, where each curve came from (default / [Needs] / bootstrap / fDarkLightLevel) |
| `hg theta [FormID]` | R11. No argument: what ranks, θ / b counts and drift from the bootstrap (means moved, mean and largest change and where, mean ln variance ratio), b's spread, the outside option now. With a hex FormID: that item's b (and its discovery boost, if newly gained), cap(i), facets, every θ·n·a term the live need vector gives it, and its largest weights under any need |
| `hg dump theta` | R11. Write every moved θ weight (beside the bootstrap's) and every b to `Huginn_Theta.csv` |
| `hg reload` | Hot-reload all settings from INI |
| `hg status` | System status: what ranks (the choice score, the bootstrap and where it came from: the file or the built-in copy, the row constant), θ entries and moved, b count, picks learned, the discovery boost (on/off, forms known, boosted now), the registries, the page |
| `hg unlock` | Clear all slot locks |
| `hg rebuild` | Force rebuild all registries |
| `hg dump all` | Every item × effect in the load order with the catalog's view (effect column, cap(i), the slot class it derives) to `Huginn_All.csv`; every build since R11 (mod authors write effect overrides from it) |
| `hg cap <FormID>` | An item's effect columns, per-stack cap, runtime cross-features, its perk-gated rows and the perk-adjusted cap (debug builds) |
| `hg dump races` | Every race, its keywords and NPC count to `Huginn_Races.csv` (debug builds) |
| `hg actors` | List the actors the target poll tracks right now: name, race, type, hostile, dead, summon and its commander, distance band; the scoring target marked (to the console and the log) |
| `hg hands` | Where each hand's weapon model hangs in both bipeds (culled, detached, missing) and the swap that put it there; for an equipped weapon that does not show (to the console and the log) |
| `hg page <N>` | Switch to page N |
| `hg reset weights` | θ back to the bootstrap, b cleared; the discovery boost's sets are kept (what the character has held is not a learned weight). The dMenu "Reset Learned Weights" button does the same |
| `hg reset all` | Full system reset (the above, registries rebuilt, every pipeline subsystem reset) |

R11 removed `hg dump spells`, `food`, `potions`, `scrolls`, `weapons`, `apparel` and `diseases` with the classifiers they printed; `hg dump all` replaces them. 0.24.57 removed `hg weights` and `hg dump weights` with the old learner.

## Update Loop

`UpdateHandler` triggers at ~100ms intervals:
1. Poll context sensors (read game state); evaluate the need vector
2. Pipeline skip check (sensor dirty flag, discretized hash, the need signature, the learner's weights-changed latch)
3. Gather candidates from the registries; filter them on their facets (cap(i)) and the hard gates
4. Every candidate ranked on μ
5. Allocate to slots (slot classes from facets, the class cap, multi-page; the wildcard key)
6. The slot hold: locks, the challenger rule, Remembrance, home keys
7. Push to the Scaleform widget + ImGui + Wheeler; log the v4 rows and `[Recs]`

## SKSE Entry Points

In `Main.cpp`:
- `SKSEPlugin_Load`: registers the messaging listener; installs the code hooks (`InstallHooks`: D3D11 Present, and the Debug input hook) before any game thread runs them
- `kDataLoaded`: ImGui, StateEvaluator, IntuitionMenu, console commands; the effect catalog's build waits for the main menu to open
- `kPostLoadGame`/`kNewGame`: registries, the learner (ChoiceLearner reads the bootstrap the first time: the file, or the built-in copy), the cosave restore, shows IntuitionMenu

## Forbidden Information (Cheating Prevention)

The system must NOT read:
- Enemy spell lists or abilities
- Hidden trap locations
- NPC inventories (before pickpocketing)
- Locked container contents
- Future events or predictions

## Critical SKSE Patterns

**MagicTarget access:**
```cpp
// WRONG — returns nullptr (RTTI-based, fails for Actor)
auto* mt = player->As<RE::MagicTarget>();
// CORRECT — use virtual function
auto* mt = player->AsMagicTarget();
```

**Scaleform string passing:**
```cpp
// WRONG — dangling pointer if backing string is destroyed before render
arg = myString.data();
// CORRECT — CreateString copies into the movie's managed heap
uiMovie->CreateString(&arg, myString.data());
```
Always use `CreateString` for string args to `GFxValue::Invoke`. Numbers and bools are value types.

**Thread safety (StateManager):**
- Copy-out pattern: accessors return copies, not references
- `std::shared_lock` for reads, `std::unique_lock` for writes
- Build state outside lock, then copy in (short critical sections)

**Scaleform thread safety:**
All `IntuitionMenu` public API methods defer GFx work via `SKSE::GetTaskInterface()->AddUITask()`. Never call `Invoke`/`CreateString` from the update thread.

**Performance:**
- Squared distance comparisons (`distanceSq < threshold * threshold`)
- Early-exit loops when target found
- Pre-compute `constexpr` thresholds

## Logging Principles

**Log transitions, not ticks.** The debug log runs at ~10 lines/sec — don't log non-events.

1. **No "nothing happened" logs.** Absence of a log line IS the signal.
2. **Dedup periodic logs.** Only log when the result changes (use `static` last-value).
3. **Log levels:** `info` = transitions/summaries (release), `debug` = diagnostics (debug only), `trace` = per-item/per-tick (effectively off).
4. **Registration lines → trace.** Summary count at `info` is sufficient.

## Documentation

- [docs/README.md](docs/README.md) — Full system design
- [docs/architecture/](docs/architecture/) — Deep-dive docs (pipeline, states, slots, UI, dMenu; doc 9 and its implementation map for the engine; `archive/` for the old learner)
- [Mod compatibility](https://github.com/LandingCrew/huginn/wiki/Mod-Compatibility) — mod compatibility guides (wiki).
  Player-facing; the Wheeler instance-identity rule lives here rather than in
  the repo. A wiki link that 404s means the page has not been created yet —
  GitHub only creates the wiki repo on the first page saved through the web UI.
- Console commands — the table under [Console Commands](#console-commands)
  above is the reference. There is no wiki page; the earlier link here pointed
  at one that was never created, for content already in this file.
- [docs/testing/TESTING-INDEX.md](docs/testing/TESTING-INDEX.md) — Test suite index and profiling guide
- [docs/roadmap.md](docs/roadmap.md) — Development roadmap and backlog
