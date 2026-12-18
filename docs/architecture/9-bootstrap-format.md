# The R8 bootstrap file (format version 1)

The offline fit (roadmap R6, `tools/fit`) hands its result to the new learner and
scorer (R8) as one JSON file: θ (needs × effect columns), u0 per need, κ, the
`recent_<family>` weights, the extra feature weights, the per-item b, and the
fitted response curves. This page is the format: what each field means, how a
score is computed from it, and the rules a reader applies. The writer is
`tools/fit/export.py` (fit and keying) with `tools/fit/bootstrap.py` (document,
text and validation); the model it describes is doc 9's
([9-context-as-learner-input.md](9-context-as-learner-input.md)) as
`tools/fit/fitlib.py` implements it.

> **0.24.57: the old engine (D2) retired; the format is unchanged.** The plugin reads the
> old engine's row features (`ln util`, `util missing`, `ln learn mult`, `ln fav`, `ln corr`,
> `ln potion`, `ln learner`) as retired: every row is `util missing` 1 and the rest 0, as engine
> B (live from 0.24.17) read them, so `util missing`'s weight is a constant every score carries
> (`Choice::Model::rowConst`) and a weight on any other is dropped and counted
> (`featuresRetired`; the shipped file's 1.36 on `ln learn mult` is one). Scores are bit-identical
> to engine B's (`tests/core/EngineBPinTests.cpp`). The shipped file is also compiled into the DLL
> (`cmake/EmbedBootstrap.cmake`): a missing or invalid `Data/SKSE/Plugins/Huginn_Bootstrap.json`
> logs an error and the built-in copy is read; the old engine's fallback ranking is gone. The
> sections below that describe the D2 feature are the fit's history.

Golden examples for R8's reader tests, written by the same code and checked by
`python tools/fit/test_fit.py`:

- [`tests/core/fixtures/bootstrap/bootstrap_v1_full.json`](../../tests/core/fixtures/bootstrap/bootstrap_v1_full.json):
  every field filled (presence + strength grading, three outcomes, `recent`,
  features, items including a light plugin, a curve).
- [`tests/core/fixtures/bootstrap/bootstrap_v1_minimal.json`](../../tests/core/fixtures/bootstrap/bootstrap_v1_minimal.json):
  the optional fields null or empty (graded, picks only).

## Versioning

- `format` is `"huginn.bootstrap"` and `version` is `1`. A reader rejects any
  other format or version: a version-2 file is not read as version 1.
- A writer may **add** fields (top level, or inside an object) without a
  version bump; a reader ignores fields it does not know.
- Removing a field, changing a field's meaning, unit or shape, or changing the
  score formula below is **version 2**.
- Needs and effect columns are matched **by name**, never by position, so a
  file stays readable when `needs.csv` or `effects.csv` gain rows (see Names).

## Text

UTF-8 JSON. Numbers are finite (no NaN or infinity), written at 6
significant digits; integers where the field says so. Objects are written one
key per line and number arrays on one line, in a fixed field order, so two
exports of the same fit are byte-identical apart from `created_utc`. On the
mage's log (76 launches, 1,865 picks, 94 needs × 243 columns, 459 items) the
file is about 650 KiB.

## Fields

| Field | Type | Meaning |
|---|---|---|
| `format` | string | `"huginn.bootstrap"` |
| `version` | int | `1` |
| `created_utc` | string | when the file was written, `YYYY-MM-DD HH:MM:SS` UTC (optional) |
| `source` | object | provenance, informational: `char` (the character id, 16 hex digits; null if several), `launches`, `first_launch`, `last_launch`, `decisions`, `picks`, `builds` ([oldest, newest] plugin build of the fitted decisions), `forms` (the form map's file name), `tool` |
| `model` | object | `spec` (the cv.py spec name fitted), `outcomes` (`"picks"`: key/wheel/menu picks; `"three"`: also the `nothing` outcome, so `u0` is present), `grading` (`"graded"`, `"presence"` or `"presence+strength"`: how an item's cap is read, below) |
| `needs` | string[K] | the need names of `theta`'s rows (`needs.csv` ids) |
| `cols` | string[J] | the effect column names of `theta`'s columns (`effects.csv` ids) |
| `theta` | number[K][J] | θ, need-major: `theta[k][j]` weighs need k against column j |
| `theta_precision` | number[K][J] | the diagonal precision of each θ weight (below) |
| `theta_strength` | number[K][J] or null | the strength block, only and always with `presence+strength` |
| `theta_strength_precision` | number[K][J] or null | its precision, with `theta_strength` |
| `theta_bias` | number[J] or null | a constant need's row (a bias-need spec); null otherwise |
| `kappa` | number | κ, the menu cost: subtracted from the score of every candidate off the page |
| `u0` | object or null | the outside option, only and always with `outcomes` `"three"`: `bias` (number) and `need` ({need name: weight}) |
| `recent` | object or null | the `recent_<family>` features (below): `window_s`, `taus_s` (number[]), `features` |
| `features` | object[] | extra row features, `{name, w}`; names from the fixed list below |
| `items` | object[] | the per-item b: `{plugin, local, name, b, precision, picks}`, keyed by the plugin that owns the FormID's load-order index (below) |
| `items_dropped` | object | {reason: count} of the fitted items not written (below); informational |
| `curves` | object | {need name: `["logistic", centre, slope]`}: response curves fitted by `tools/fit/curve.py` |
| `provenance` | object | optional, informational, never checked: how the spec was chosen (the data, the yardstick, the gate); `export.py --provenance` (0.23.54); `hand_edits` (0.24.31) records a weight changed by hand after the fit. Such a pair is listed in `core/Bootstrap.h` `kReseededTheta` with the sha256 of every file the edit replaced: a save whose THTA names one of those takes the file's value for it on load (`ChoiceCosave::MergeTheta`'s `reseed`); a save under the edited file or a later one (a refit) keeps its own, so it lands once per character |

## The score

For a decision d (a context) and a candidate item i, with n(d) the need vector
(as the build's `[Needs]` curves compute it, but see `curves`):

```
s_i(d) = sum_k n_k(d) * T_k(i)                       needs x effect columns
       + sum_f r_f(d) * T_f(i)                       recent_<family>, if present
       + sum_j theta_bias[j] * x_ij                  if theta_bias is not null
       + b_i                                         items (0 for an item not in the file)
       + sum_f w_f * feature_f(i, d)                 features
logit_i(d) = s_i(d) - kappa * [i is off the page]    the menu: held, not shown
u0(d)      = u0.bias + sum_k u0.need[k] * n_k(d) + sum_f recent.features[f].u0 * r_f(d)
P(i | d)   = exp(logit_i) / (exp(u0) + sum_l exp(logit_l))      (u0 = -inf with outcomes "picks")
```

`T_k(i)` is the item's term for need k; how it reads the item's cap depends on
`model.grading`. With `cap_j(i)` the item's graded value in column j (the
effect catalog's cap, `core/EffectMapper.h`; 0 where the item has none) and
`x_j(i)` the runtime cross-feature that names column j, if any
(`effect/CrossFeatures.h`; 0 otherwise):

| `grading` | `T_k(i)` |
|---|---|
| `graded` | `sum_j theta[k][j] * (cap_j(i) + x_j(i))` |
| `presence` | `sum_j theta[k][j] * (1[cap_j(i) > 0] + x_j(i))` |
| `presence+strength` | `sum_j theta[k][j] * (1[cap_j(i) > 0] + x_j(i)) + theta_strength[k][j] * (cap_j(i) - 0.5) * 1[cap_j(i) > 0]` |

A cross-feature adds to the `theta` block only, never to `theta_strength`.
Cross-features that name no effect column (`covered`, 0.23.46) are in no term:
the format-v1 fit does not read them. The live scorer separately adds
`theta_covered * covered(i)`, seeded from `[Scoring] fCoveredPrior`, learned
online and persisted in THTA. The fitted file score is therefore not the
complete live score.

**Scoped needs** (0.24.43, `core/NeedScope.h`): a need whose `needs.csv`
`scope` is `obvious` (`lock_in_crosshair`; `weapon_charge_deficit` since
0.24.46) reads only the columns of its own obvious pairs: in `T_k(i)` the sum
over j runs over those columns, and the rest of its `theta` (and
`theta_strength`) row is left unread, though it stays in the file and the
cosave. Since 0.24.44 the fit applies the same mask (`fitlib.scope_reach`) and
`export.py` writes the out-of-scope weights 0 with the prior's precision; a
file written before then can carry other weights on such a row (the shipped
file's `weapon_charge_deficit × weapon_enchanted`, 1.51), which the plugin does
not read.

**Hand needs** (0.24.69, `core/NeedScope.h` `Hand`): a need whose `needs.csv`
`scope` is `hand` (`hands_empty` and the eleven `loadout_*` needs: what is in
hand) is left out of `T(i)` for an item whose cap carries `narcotic`, in every
column; for every other item it reads its whole row. The file is unchanged
(the weights are the row's); the plugin keeps a second set of the tick's
column sums without these needs for a narcotic's score and variance, and the
fit takes their part off a narcotic's rows (`fitlib.hand_needs`,
`Model.hand_part`).

`theta_bias` reads the item the same way, with the bias need fixed at 1
(`T_bias(i)` with `theta_bias` as its row). The writer refuses a bias need with
`presence+strength` (its strength row has no field), so `theta_bias` comes only
with `graded` or `presence`.

### `recent`

`r_f(d)` for each entry f of `recent.features` (`family` names an effect
column, `tau_s` one of `taus_s`; `fitlib.recent_families`, doc 11 step 2):

- **Times.** A pick's time is the moment it was decided: its `utc` less its
  `confirmMs` (the confirmation delay; 0 when absent), `fitlib.pick_time`. The
  decision d is timed the same way (a `nothing` record by its context's
  `utc`).
- **The previous pick.** The latest pick strictly before d's time in the same
  launch and load generation (`gen`), d itself excluded. Only usable picks
  count: an outcome other than `nothing`, with a context, with a chosen row
  (the log's `row` names one; a chosen item without a cap still counts, and
  then gives 0), not of a transient spell (LoreRim's Arcane
  Anchor), and not from the SimonRim test list (`list` `simonrim-essentails`).
  A live reader that filters otherwise computes other values than the ones
  each entry's `theta` was fitted on.
- **The value.** With `age` = d's time less that pick's time: if `age <=
  window_s` and the picked item's cap has `cap_family > 0`, then
  `r_f(d) = exp(-age / tau_s)`, else 0.
 Each entry carries its own row:
`theta` (number[J]), `theta_strength` (with `presence+strength`), `precision`,
and `u0` (with outcomes `"three"`). `T_f(i)` reads the item as `T_k(i)` does.
Only the families seen in the fitted log are listed; a family absent from the
file contributes 0.

### `features`

| `name` | `feature_f(i, d)` |
|---|---|
| `ln util` | the old engine's utility of i in d: `ln(max(utility, 1e-6))`, 0 when i has none |
| `util missing` | 1 when the old engine gave i no utility in d, else 0 |
| `slot 0` .. `slot 7` | 1 when i is shown in that slot of the page in d, else 0 (a position term: it describes a page that exists; it cannot build one) |
| `ln learn mult` | the old learner's multiplier in i's utility: `ln(max(1 + lambda(alpha) * learningScore, 1e-6))`, with `learningScore = alpha * est + (1 - alpha) * prior + beta * ucb + rec` and `lambda(alpha)` as `UtilityScorer` computes them (FeatureBanditLearner's estimate, confidence and UCB, PriorCalculator's prior, UsageMemory's recency), when the old engine scored i in d (i passed its floors); 0 otherwise |
| `ln fav`, `ln corr`, `ln potion` | `ln(max(m, 1e-6))` of the old engine's favourite, correlation and potion multiplier of i in d, on the same rows as `ln learn mult`; 0 otherwise |
| `ln learner` | `ln(max(1 + lambda(alpha) * (alpha * est + rec), 1e-6))`: the old learner's per-item state alone (no prior, no UCB), on every row whose item the learner has a record of (in the fit: the latest earlier v2 record that holds the item, its recency only from d's own record); 0 otherwise |
| `eligible` | 1 when i passed the candidate filters in d (the v3 row's `eligible` flag), else 0 |

`ln util` and `util missing` read the old engine's ranking, the hand-tuned layer
R8 and R11 retire (roadmap R6, "Open for R8"); a file without them fits the
model on its own.

The old score's components (added in 0.23.54 for R6's real fit, the R8
component test of 2026-10-29) split `ln util` = `ln ctx + ln learn mult + ln fav
+ ln corr + ln potion` (UtilityScorer: `util = ctx (1 + lambda learn) corr
potion fav`, which the v2 log reproduces to a median relative error of 1e-4).
`ln learn mult` with `util missing` is the minimal part of the old score that
passed R6's gate; it drops the hand-tuned context weights as a score term but
still needs the old learner and the old floors (which rows are scored) live.
`ln learner` with `eligible` needs only the old learner's per-item state. In the
fit these come from the v2 log (`Huginn_Selections.jsonl`) joined to the v3
pick by form and time (within 2 s): rows of a pick without a v2 record (armour
picks write none) read 0 for `ln learn mult`, so a live reader that computes it
for every scored row gives it on rows the fit saw as 0. The same zeros leak
into the evaluation: an all-zero decision tells the model the pick was an
unscored item, so D2 and D5 catch 74% of the 27 unjoined tested picks (tbra,
whose `ln util` comes from v3, 52%; A* 0%). The shipped file's `provenance`
carries the yardstick on the joined picks only (`metrics_online_joined`;
roadmap R6, the real fit). A version-1 reader
written before 0.23.54 rejects these names (rule 8); none existed then.

### `curves`

`curves[need] = ["logistic", centre, slope]` is that need's response curve,
`1 / (1 + exp(-slope * (x - centre)))` (`core/ResponseCurve.h`: kind
`logistic`, p1 = centre, p2 = slope). θ in the same file was fitted with the
need read through it (`export.py` re-reads the logged input), so a reader that
uses this θ uses this curve for that need (in place of the `[Needs]` line, or
by writing it there). Today: `encumbrance`, fitted from the player's
carry-weight picks from a documented prior on its centre near 0.9 (roadmap R6;
doc 11 section 3, decision 1).

## Precision

**Audit caveat (0.24.32):** item precision below describes the exporter and
online implementation's per-row approximation. For multiple stacks sharing
one FormID bias, it is not the shared parameter's diagonal Hessian: that is
`q * (1 - q)`, where `q` is the sum of those stacks' probabilities. See
[audit A3](12-source-audit.md#a3-medium-shared-item-bias-precision-is-overcounted).

`theta_precision[k][j]` (and the strength, recent and item precisions) is the
diagonal of the posterior's curvature at the fit: the weight's Fisher
information over the fitted decisions (doc 9's P4, `fitlib.Model.info`:
`sum_d n_k(d)^2 Var_p(x_kj)`) plus the prior's precision `1 / sigma^2`
(`sigma_obv = 1` for an obvious pair, `sigma_dense = 0.3` otherwise, so a weight
no decision informs reads `1 / 0.09 = 11.1111`). An item's precision is
`sum P (1 - P)` over its choice-set rows plus `1 / sigma_b^2` (`sigma_b = 0.5`:
4). It seeds the learner's uncertainty: the cosave's `THTA` keeps {μ, σ²} per
weight ([9-implementation-map.md](9-implementation-map.md), Cosave), so
μ = θ and σ² = 1 / precision.

## Items

An item is keyed by the plugin that **owns its FormID's load-order index**
and its **local FormID** within that plugin, so the key survives a load-order
change. A runtime FormID is the owner's index in its high bits (the top byte
for a full plugin, `FE` plus a 12-bit light index for a light one) and the
local id in its low bits; CommonLib's `TESDataHandler::LookupForm(local,
plugin)` rebuilds it from the named plugin's own index:

- `plugin`: the index owner's file name as the game reports it; compare
  without case.
- `local`: 6 upper-case hex digits: the low 24 bits of the runtime FormID for a
  full plugin, the low 12 bits for a light one (`FE xxx yyy`: `"000yyy"`).
  CommonLib resolves it with `TESDataHandler::LookupForm(local, plugin)`; a
  null result (the plugin or the record is gone) means the item is skipped.

The owner is **not always the defining plugin** (`TESForm::GetFile(0)`, the
first file that has the record). A plugin can create a record inside a
master's FormID space (an injected record): its FormID carries the master's
index, while `GetFile(0)` names the plugin that created it. LoreRim's dump has
one: `FE97B053` "Drunkness Monitor" is defined by `BOOB - Requiem.esp` at
`BOOB.esp`'s index `FE97B` (`BOOB - Requiem.esp` owns `FE97C`); keyed by
`GetFile(0)`, `LookupForm(0x053, "BOOB - Requiem.esp")` would give `FE97C053`,
another or no record. It is keyed `{"plugin": "BOOB.esp", "local": "000053"}`.
A writer that reads `GetFile(0)` (as `hg dump all` does) must map each index to
its owner; a writer inside the game can take the owner straight from the load
order (`TESDataHandler`'s file at that index).
- `name`: the item's name in the form map, for reading only.
- `b`: the per-item term. It is this character's: it may not transfer to a new
  character (θ is meant to). Whether R8 applies b from another character is
  R8's decision.
- `precision`: as above. `picks`: how often the fitted log picked it.

The writer (`tools/fit/export.py`) reads the runtime FormID → defining plugin
map from `hg dump all`'s CSV (`Huginn_All.csv`, one row per effect: `kind`,
`formID`, `plugin` = `GetFile(0)`, `name`) and infers each index's owner from it
(`bootstrap.index_owners`): every plugin owns one index and appears at its own
index and at the indices it injects into, so an index goes to the one plugin
seen there that can own no other (every other index it appears at is owned
already), repeated until nothing changes. On LoreRim's dump every one of the
658 indices resolves, and the one injected record above is keyed by `BOOB.esp`.
One case the dump cannot show: a plugin whose dumped forms are all injected
into a master that has no dumped form of its own is taken as that index's
owner. Not written, and counted in `items_dropped` by reason:

- `dynamic (FF)`: a form made in game (player potions, enchanted gear): it has
  no plugin and its id is meaningful only within one load;
- `not in the form map`: the dump lacks the form (a dump older than the log, or
  a load order that changed);
- `index owner unknown`: two or more plugins could own the form's index (each
  is seen only there), so the key would be a guess; the writer prints a
  WARNING naming them;
- `kind differs from the form map`, `name differs from the form map`: the dump
  names another record at that FormID than the log did (a load order change;
  light plugins shift when a list update adds or removes one).

These checks drop every wrong key **they can see**, not every wrong key. The
kind is checked for every item, the name only for picked items (the log names
only what was picked). So after a load order change, an item never picked whose
kind matches the other record's by chance is keyed to that record, and the one
case `index_owners` cannot see (above) keys an index to the wrong plugin. On
the mage's log the load order did change mid-log (the 14 forms the 2026-10-10
dump lacks are all light forms first seen from launch 20261017 on), yet every
one of the 24 picked light items matches the dump by name. A reader should
therefore cross-check what `LookupForm` returns: its form type against the
item's kind, and its name against `name` (which the file carries), and skip an
item that disagrees.

## Names

`needs` and `cols` name `theta`'s rows and columns. A reader maps each name to
its build's index:

- a name the build does not know is skipped (its row or column contributes
  nothing);
- a need or column the build has and the file lacks takes its prior: θ0 =
  `+T0` (1) for an obvious pair of `effects.csv` (`-T0` for a need written
  `-need` there, such as `in_combat × heal_slow` and `combat_regen_ok ×
  kind_food`; 0 for the `overshoot_*` pairs), 0 otherwise, with the prior's
  precision (1 for an obvious pair, 11.1111 otherwise). The reader gives only
  the sign (`core/ObviousPairs.h`); the offline fit also multiplies a few
  pairs by `tools/fit/fitlib.py` `PAIR_STRENGTH` (the element resist pairs,
  2.5; `ally_injured × restore_health_other`, 4.19213), so a pair the file
  lacks starts weaker in the plugin than in a refit
  (`docs/architecture/9-hand-tuned.md`);
- the same applies to `u0.need`, `recent.features[].family` and `curves`.

## Reader rules

What `bootstrap.validate` checks, and what a version-1 reader rejects:

1. `format` and `version` as above.
2. `model.grading` and `model.outcomes` from the lists above.
3. `needs` and `cols`: non-empty strings, no duplicates.
4. `theta` and `theta_precision`: K rows of J finite numbers, every
   precision above 0 (σ² = 1 / precision).
   `theta_strength` and `theta_strength_precision`: the same shape (precisions
   above 0), present exactly when `grading` is `presence+strength`. `theta_bias`: null or J
   numbers, and null with `presence+strength`.
5. `kappa`: a number.
6. `u0`: present (`bias`, and `need` with names from `needs`) exactly when
   `outcomes` is `three`; null otherwise.
7. `recent`: null, or `window_s` and `taus_s` (`window_s` equal to the largest
   of `taus_s` when there is one: `fitlib.recent_families` reads the window as
   `max(taus)`, so a file that differed would score values it was not fitted
   on), and each feature's `family` in
   `cols`, `tau_s` in `taus_s`, `theta` and `precision` (and `theta_strength`
   with `presence+strength`) of J numbers, every precision above 0, `u0`
   exactly with `three`.
8. `features[].name` from the list above, `w` a number (the list grew in
   0.23.54; no reader predates it).
9. `items[]`: `plugin` a non-empty string, `local` 6 upper-case hex digits,
   `b` and `precision` numbers, `precision` above 0, no two items with the
   same plugin (ignoring case) and local.
10. `curves`: needs from `needs`, each `["logistic", centre, slope]` with a
    slope other than 0.

## The reader (R8.2, 0.23.56)

`core/Bootstrap.{h,cpp}` on `core/MiniJson.{h,cpp}`; the plugin's
`learning/ChoiceLearner` reads `Data/SKSE/Plugins/Huginn_Bootstrap.json` once,
at the first game load (the build installs it there beside `Huginn.ini`:
`src/CMakeLists.txt`, `install` and `COPY_OUTPUT`). Notes on what it does
beyond the rules above:

- **Rejection is whole.** A parse error or any rule violated logs one error
  (the first three problems) and the new model stays off: no shadow scores, no
  `bootstrap` in the v3 head. The old engine is unaffected.
- **JSON.** Strict RFC 8259 (no NaN or infinity literals, which rule 4's finite
  numbers exclude anyway); a repeated key keeps the last value, as Python's
  `json` does; numbers read through `std::from_chars`, correctly rounded, so a
  weight reads the same double the fit's Python reads.
- **Names.** As above. The prior of a missing pair comes from
  `core/ObviousPairs.h`, generated from effects.csv's `obvious_needs` by
  `tools/effects/make_obvious_pairs.py` (a host test checks the two agree).
  The shipped file predates three of the build's needs (`time_to_edge`,
  `edge_approach`, `loadout_quarterstaff`) and seven of its columns
  (`narcotic`; 0.24.33-0.24.34's `heal_slow`, `total_restore_health` /
  `_magicka` / `_stamina` / `_health_other` and `rate_per_magicka`): their rows
  and columns read the prior. The
  recent rows a file lacks are filled for the build's families (effects.csv's
  family level, then the `kind_*` columns: `fitlib.recent_families`' list) at
  each of the file's `taus_s`, at the dense prior. A recent row's strength
  block (presence + strength) has no precision in version 1: it keeps the
  dense prior's variance.
- **theta_covered** is not in version 1 (the fit did not read `covered`). It
  starts at `[Scoring] fCoveredPrior` (default -1) with precision 1 and is
  learned online (doc 11 step 5).
- **Fixed weights.** `kappa` and `features[].w` carry no precision in version
  1, so the learner holds them at the file's values (no belief to update).
- **Features the plugin supplies:** `slot N` and `eligible`. Since 0.24.57 the
  old engine's features are retired: `util missing`'s weight is the row
  constant (every row reads it as 1), and a weight on `ln util`, `ln learn
  mult`, `ln fav`, `ln corr`, `ln potion` or `ln learner` is read, counted as
  retired and dropped (each reads 0). Until 0.24.57 the plugin supplied `ln
  learn mult` and `util missing` from the old engine (the D2 feature).
- **Items.** `TESDataHandler::LookupForm(local, plugin)`; an item is skipped
  and counted when the form is gone, when its form type is not one the effect
  catalog describes (spell, scroll, alchemy item, weapon, ammo, armour, soul
  gem, light: the file names no kind, so "kind" is checked as "a catalog
  kind"), when its name differs from `name` (exactly, or on the ASCII bytes
  when either holds a byte >= 0x80: the dump's CSV reader replaces cp1252
  bytes), or when another item already resolved to the same form. An item
  whose `name` is empty is not name-checked (only its kind is), so a writer
  should give every item its name; the shipped file names every item. One
  info line names the counts, the parse time and the file's SHA-256.
- **b and the character (`[Learning] sBootstrapBias`, roadmap R6 open point
  4).** `match` (default): the file's b seeds the learner only when the save's
  character (the cosave's HCID) is the file's `source.char`; theta applies to
  every character. `always`, `never`. Taken at each load. A file fitted on
  several characters has `source.char` null (the 2026-12-11 fit), so under
  `match` no character takes its b: per-item preferences start fresh, by
  design (the log says `file character several`).
- **Curves.** The file's curves re-read their need from the logged input
  (`curve.with_curve`) for the new model only; the `[Needs]` lines and the old
  engine are untouched. `ChoiceLearner::Curves()` hands them to PR 3's need
  evaluator.
- **Replay equivalence.** `tools/fit/export_scores.py` writes fitlib's per-row
  logits under a file; `tests/core/ChoiceReplayTests.cpp` reproduces them to
  1e-5 (on the checked-in synthetic fixture, and on the mage's 1,865 fitted
  decisions through `HUGINN_REPLAY_FIXTURE`: largest difference 9e-11, hit@8,
  page hit@1 and NLL identical).

## Producing one

```sh
cd <scratch work directory>                       # tools/fit/README.md: where files go
python <repo>/tools/fit/v3load.py <SKSE>/Huginn_Selections_v3-*-1.jsonl <SKSE>/Huginn_Selections_v3.jsonl --char <id>
python <repo>/tools/fit/curve.py                  # -> curve_encumbrance.json (optional)
python <repo>/tools/fit/export.py --spec "theta + b + recent_<family>" --curve curve_encumbrance.json \
       --forms <SKSE>/Huginn_All.csv              # -> bootstrap.json
```

`hg dump all` in game writes `Huginn_All.csv`; run it on the load order the log
was written with. The spec is the one R6's yardstick chose (`honest.py`); the
default is `theta + b + recent_<family>`.

## The shipped file (R6, 0.23.54)

[`configs/Huginn_Bootstrap.json`](../../configs/Huginn_Bootstrap.json) is R6's
real fit: the mage (`FEFD1B039AC78799`), 1,865 picks in 76 launches
(2026-10-09 to 2026-10-28, builds 0.23.15 to 0.23.44), spec
`theta + b + recent + learn mult (D2)`, chosen by R6's gate on the online
replay (roadmap R6), with the fitted encumbrance curve and
`loadout_two_handed` held at its prior (`source.held_needs`). Its
`provenance` field names the log files (with their SHA-256), the pick range,
the builds, the spec, the reasons, and the yardstick of every spec R6 compared
(online and CV). It was written by:

```sh
python <repo>/tools/fit/export.py --spec "theta + b + recent + learn mult (D2)" \
    --curve curve_encumbrance.json --forms <SKSE>/Huginn_All.csv \
    --hold-needs loadout_two_handed --provenance provenance.json --out Huginn_Bootstrap.json
```

`configs/` holds the files the build installs into `Data/SKSE/Plugins/`
(`Huginn.ini`, `Huginn_Overrides.ini`, and since R8.2, 0.23.56, this one as
`Data/SKSE/Plugins/Huginn_Bootstrap.json`, beside `Huginn.ini`; the reader
above). A refit replaces the file in place (the same name), with its
provenance.
