# tools/fit -- the R6 trial fit over selection log v3

Offline scripts that read `Huginn_Selections_v3.jsonl` (the selection log v3,
[docs/architecture/9-selection-log-v3.md](../../docs/architecture/9-selection-log-v3.md))
and fit doc 9's choice model, its baselines and a set of sensor audits. They
were the trial fit of 2026-10-11 that found the sensor bugs fixed in 0.23.41.
Python 3 with numpy; nothing here runs in the game or the build.

## Where files go

Run every script from a **scratch work directory** outside the repository
(or set `HUGINN_FIT_WORK`): `v3load.py` writes `v3.pkl` there, the others read
it and write their `.txt` / `.pkl` outputs beside it. A work directory inside
the repository is refused, so no data or output is committed (`.gitignore`
here is a second guard).

The baselines that read the old engine's context weights also read the v2 log
(`Huginn_Selections.jsonl`): `HUGINN_FIT_V2`, else the file of that name next
to the v3 file `v3load.py` read, else none (those baselines then read NaN).
`effects.csv` (the obvious pairs) comes from `docs/architecture/9-data/`.

The v3 file rotates at 64 MiB (`Huginn_Selections_v3-<launch>-1.jsonl` is an
older part; give every part, oldest first: on 2026-10-28 there are two,
`-20261015-180003-1` and `-20261029-022335-1`); `v3.pkl` is ~120 MB. `v3load.py` takes under a
minute; a 10-fold `cv.py picks` takes about half an hour, `three` a few hours.
Run them at low priority while the game is up (PowerShell: start the process,
then set its `PriorityClass` to `Idle`), and without `python -I`: the scripts
import their siblings (`common`, `fitlib`) by name.

## Run order

```sh
cd <scratch>
python <repo>/tools/fit/v3load.py <SKSE>/Huginn_Selections_v3-20261015-180003-1.jsonl <SKSE>/Huginn_Selections_v3-20261029-022335-1.jsonl <SKSE>/Huginn_Selections_v3.jsonl --list
python <repo>/tools/fit/v3load.py <same files> --char FEFD1B039AC78799
python <repo>/tools/fit/inspect_heads.py "<same v3 file>"   # optional: what changed between heads
python <repo>/tools/fit/audit.py        # -> audit.txt
python <repo>/tools/fit/sensors.py      # -> sensors.txt
python <repo>/tools/fit/sensors2.py     # -> sensors2.txt
python <repo>/tools/fit/evidence.py     # -> evidence.txt
python <repo>/tools/fit/cv.py picks     # -> cv_picks.pkl, cv_picks.txt (also on stdout); also: three, sens
python <repo>/tools/fit/pairs.py        # -> pairs.txt (reads cv_picks.pkl)
python <repo>/tools/fit/drift.py        # -> drift_picks_three.txt, fit_all_<mode>.pkl
python <repo>/tools/fit/gradcheck.py    # optional: fitlib's gradient against finite differences
python <repo>/tools/fit/honest.py       # -> honest_picks.txt/.pkl: online (train-on-past) beside CV, the R6 gate
python <repo>/tools/fit/curve.py        # -> curve_encumbrance.txt/.json: the encumbrance curve (R6)
python <repo>/tools/fit/export.py --curve curve_encumbrance.json --forms <SKSE>/Huginn_All.csv   # -> bootstrap.json (R8)
```

`tools/fit/run_full.sh <work dir> [--char ID]` runs all of it on every log with the synthetic
decisions and the weight bounds, at Idle priority (below, [run_full.sh](#run_fullsh----the-whole-pipeline)).

`<SKSE>` is `<Documents>/My Games/Skyrim.INI/SKSE`. `v3load.py` first; `pairs.py`
after `cv.py picks`; `export.py --curve` after `curve.py`. The rest only need
`v3.pkl` (`honest.py` reuses `cv_picks.pkl` when it was written for the same
decisions, folds and seed).

### v3load.py

`python v3load.py <file> [<file> ...] [--char <id>] [--list]`

- **files, oldest first**: the rotated part(s), then the current file. Each is
  read on its own (every file starts with a head; a launch cut by the rotation
  starts again with a head in the next file). A torn line (the last one of a
  copy taken while the game writes) is skipped and counted (`bad`).
- `--list` prints every character and every launch with its list, build and
  decision counts by outcome, and writes nothing. Run it first to find the id.
- `--char <id>` keeps one character's decisions (`dec.char`) and its launches'
  contexts; the other characters never reach `v3.pkl`. The R6 fit is the mage,
  `FEFD1B039AC78799` (`3F3E2A8817962D59` is the earlier soak character).
- New need ids and record fields: needs, columns and cross-features are mapped
  by name, so a need a later build adds (`time_to_edge`, `edge_approach` in
  0.23.48) is a new column that reads 0 in contexts logged before it, and a
  record field the loader does not know is kept as written. Decision fields an
  older build did not write take the defaults in `DEC_DEFAULTS`.

### cv.py

`python cv.py [picks|three|sens] [--folds K] [--seed S] [--loo] [--spec TEXT ...] [--since V] [--until V] [--split-at V ...] [--split-needs all|NEED ...] [--laps once|all|none]`

- **Folds**: grouped K-fold by launch, `--folds 10` and `--seed 1` by default
  (`fitlib.launch_folds`): no launch is in two folds; the same seed gives the
  same folds; launches are dealt to the fold with the fewest key/wheel picks.
  `--loo` is the old leave-one-launch-out (~9 h on 288 launches).
- `--spec` keeps the specs whose name contains any of the texts. A smoke run:
  `cv.py picks --folds 2 --spec "A* fit (ln util)" "theta + b (doc 9)"`.
- **Build segmentation** (the head's `build`, `fitlib.version`): `--since` /
  `--until` keep the decisions logged by plugin versions in that range
  (inclusive). `--split-at 0.23.41` cuts them into segments: the yardstick is
  also reported per segment, and the `split` specs (only listed with
  `--split-at`) give the needs in `--split-needs` one column per segment
  (default: the needs whose sensor changed at 0.23.41, the target families,
  and the needs whose data changed at 0.23.51, `fitlib.BUILD_SPLIT_NEEDS`;
  `all` splits every need).
- **Laps** (0.23.51, the `three` group): an open need episode writes a
  `nothing` record for every unanswered stretch of 60 active seconds
  (`ep.why: "lap"`,
  [schema, Laps](../../docs/architecture/9-selection-log-v3.md#laps)), one per
  need open at the lap tick. The stretches one tick cuts do not all share a
  context: one begun by the previous lap (`ep.lap` > 0) carries that lap's
  context, an episode's first stretch (`ep.lap` 0) its onset's. They share the
  tick, which the records' `(launch, gen, utc)` names (`fitlib.lap_tick`; the
  game writes one utc per batch). `--laps once` (default) keeps one record per
  lap tick, so a slice weighs once however many needs were on (the lowest-seq
  one begun by a lap, whose context is the slice's start; else the lowest-seq
  one); `all` keeps every one; `none` drops them (the data a build before
  0.23.51 logged). `fitlib.build(laps=...)`; a decision's `meta` carries
  `ep_why`. `v3load.py --list` shows how many of the `nothing` records are
  laps. **Logs written before 0.23.51 have no laps and the old
  `loadout_two_handed`:** read [Reading logs written before
  0.23.51](#reading-logs-written-before-02351) before a `three` fit over them.
- **The yardstick**, for every spec against **A\*** (the old engine's ranking
  replayed from the logged utilities) on the same choice sets, with a
  bootstrap-over-launches 95% interval on model − A\*:
  `key/wheel hit@8`, `menu hit@8`, `all picks hit@8` (key + wheel + menu
  pooled), `page hit@1` and `page NLL` (key/wheel picks whose chosen row was on
  the page). A\*'s within-page probabilities are softmax(β · ln util), β fitted
  on the other folds' pages (`fitlib.page_temperature`): its page NLL is the old
  ranking at its best scale, not raw utilities read as logits.
- Specs added for R6: presence grading and presence + strength (doc 11 step 1),
  `recent_<family>` (doc 11 step 2: the families of the item picked last in the
  launch, `exp(-dt / 5 s)` and `exp(-dt / 30 s)` up to 30 s), and the old
  utility as a feature (`A* feature`), alone and with `recent`.
- Every result list in `cv_<group>.pkl` is aligned with its `meta`, one entry per
  decision; `yardstick` holds the tables, `fold_of` the folds.
- `theta + recent + A* feature (no b)` (0.23.52): the rehearsal's best variant
  without the per-item b, which belongs to this character (the verifier of
  2026-10-28: b costs hits on items the training set never picked).
- The old score's components (0.23.54, the R8 component test of 2026-10-29,
  ported for the real fit; `fitlib.row_features`): which part of ln(old util)
  does the work. All are θ + b + κ + `recent_<family>` plus:
  - `... + learn mult (D2)`: `ln learn mult` = ln(1 + λ(α) · learningScore),
    the old learner's multiplier in the utility, on the rows the old engine
    scored, and `util missing` (the not-scored flag);
  - `... + learn mult + fav/corr/potion (D5)`: D2 plus the favourite,
    correlation and potion multipliers;
  - `... + old learner state (L1)`: `ln learner` = ln(1 + λ(α) · (α · est +
    rec)), the learner's per-item state without the prior and the UCB, carried
    forward from the latest earlier v2 record that holds the item
    (`fitlib.learner_before`: the same character; a dynamic FF form only in the
    same launch and load), and `eligible` (the row's flag): no old scorer.

  They read the v2 log (`Huginn_Selections.jsonl`, joined by form and time
  within 2 s; `fitlib.load_v2` keeps every candidate's learner breakdown). With
  no v2 log they read 0.

### honest.py -- the honest yardstick

`python honest.py [picks|three] [--every N] [--min-train N] [--spec TEXT ...] [--folds K] [--seed S] [--since V] [--until V] [--nboot N] [--maxiter N] [--no-cache]`

Grouped K-fold trains on launches after the held-out one too, so a held-out
pick of an item the player only took up later is fitted from its future (the
R6 verifier, 2026-10-28). `honest.py` adds what R8 would have scored live, a
**train-on-past online replay**, and reports it beside the CV on the same
decisions:

- **Schedule** (`fitlib.online_chunks`): decisions in log order (launch, then
  seq). A launch is tested once the earlier launches hold `--min-train` picks
  (default 150; never 0). Within it, every `--every` picks (default 5) the
  model is refitted on every earlier launch plus the launch's earlier
  decisions, warm-started from the previous refit, and scores the next
  `--every` picks. A\*'s page temperature is fitted on each chunk's past too;
  its ranking (so its hit@8) does not depend on the schedule.
- **Reported**, per spec and for A\*: key/wheel hit@8, menu hit@8, all picks
  pooled hit@8, page hit@1 and page NLL, each as the level with its
  bootstrap-over-launches interval and as model minus A\* with its interval,
  for `CV (all)` (cv.py's numbers), `CV (online)` (the same CV results on the
  decisions the online replay tested) and `online`; and **R6's gate** on each
  (`fitlib.gate`, roadmap R6: menu lower end > 0 and pooled upper end >= 0).
  The online verdict is the honest one; `CV (online)` against `online`
  separates the schedule from the decision set.
- **Specs**: the cv.py specs whose name contains a `--spec` text; by default
  `honest.HONEST_DEFAULT`: θ + b, θ + b + `recent_<family>`, θ + b + recent +
  A\* feature, and the same without b. Split and latest-caps specs are refused.
- **Cost**: one fit per chunk (about 380 on the mage's 1,865 picks at
  `--every 5`), 30 to 40 minutes per spec with numpy on 6 threads (the
  verifier's run: 1,780 to 2,360 s), longer on fewer. Each spec's online and
  CV results are cached in the work directory
  (`honest_cache_<kind>_<group>_<hash>.pkl`, keyed by `fitlib.data_key`: every
  array the fit reads, the obvious pairs and `fitlib.py`'s code; plus the
  spec, the schedule and `--maxiter`), so run one process per spec
  (`--spec`), then one naming them all to combine; a rebuilt `v3.pkl` or a
  `fitlib.py` change refits; `--no-cache` refits always. It loads the v2 log as
  cv.py does (0.23.54: the learner features read it, and `fitlib.data_key`
  covers them), so the two give the same key. CV results come from
  `cv_<group>.pkl` only when cv.py wrote it with the same `data_key`, folds,
  seed and maxiter (cv.py fits at `CV_MAXITER`, 300; so `--maxiter 300`
  reuses it), and only for a spec whose definition there (`cv.spec_key`) is
  the current one: a spec redefined in cv.py under the same name refits. The `ctx` and `cheap` specs (the old context weights) are refused:
  they are cv.py baselines, and the data key leaves out the slot classes
  `cheap` reads (`fitlib.DATA_KEY_SKIP`).
- **Port of the verifier's scripts** (`r6-verify/online.py`, `fwd_launch.py`,
  `combine.py` in the 2026-10-28 session scratchpad): the same schedule (chunks
  of 5 picks, warm start, 150 picks before the first tested launch, launch
  bootstrap with 2,000 draws), with the A\* temperature fitted on the past
  instead of on the CV folds, and the yardstick's metrics. `--every` larger
  than any launch is the verifier's per-launch refit (`fwd_launch.py`).

### curve.py -- the encumbrance curve

`python curve.py [--need encumbrance] [--col utility_carry_weight] [--spec NAME] [--three] [--all-pairs] [--prior-centre 0.9] [--prior-centre-sd 0.05] [--prior-slope 40] [--prior-slope-sd 0.5] [--rounds 10] [--quick-profile] [--since V] [--until V]`

Roadmap R6 and doc 11 decision 1: the encumbrance curve is fitted from the
player's carry-weight picks, from a documented prior on its centre near 0.9.

- **Model**: the need's column reads `logistic(in; c, s)` of the logged input
  (`ctx.in`, now in `build()`'s `IN`), and (c, ln s) are fitted with doc 9's
  model: a coarse start over c, then coordinate ascent (model, then curve).
  Only the need's **obvious pairs** read the curve (encumbrance x
  `utility_carry_weight` and its `~strength` twin; `Model(theta_fixed=...)`
  holds the rest of the row at its prior centre). With every pair free
  (`--all-pairs`), a low centre turns the need into a "heavily loaded"
  indicator that its 243 dense weights fit to anything correlated with the load
  (the mage's log: the data's NLL fell monotonically to c 0.70).
- **The prior** (the user's answer, recorded as a statement, not derived):
  `c ~ Normal(0.9, 0.05^2)`; `ln s ~ Normal(ln 40, 0.5^2)` (the shipped slope).
  `--prior-*` override it for a test.
- **Spec**: default `theta + b, presence + strength` (doc 11 decision 5:
  Feather's carry-weight grade is 0.0046, which cancels the pair under the
  current grading).
- **Reported**: the carry-weight picks and their load ratios, the start scan,
  the fitted (c, s) with a Laplace interval, the pair's weights, and the
  profile over c with the model refitted at every point (`--quick-profile`:
  held at its fit, conditional), with a WARNING if its best centre is on the
  grid's edge. `curve_<need>.json` carries the curve, its interval, the prior
  and the `[Needs]` line (`encumbrance = logistic <c> <s>`).

### export.py -- the R8 bootstrap file

`python export.py [--spec NAME] [--three] [--forms Huginn_All.csv] [--curve JSON ...] [--out bootstrap.json] [--since V] [--until V] [--maxiter N]`

Fits one spec on every kept decision and writes the bootstrap file, format
version 1: [docs/architecture/9-bootstrap-format.md](../../docs/architecture/9-bootstrap-format.md)
(the fields, the score formula, the reader rules). `bootstrap.py` builds,
writes (deterministic text) and validates the document.

- θ (needs x effect columns) with its diagonal precision; θ's strength block
  for presence + strength; κ; u0 per need for a three-outcome spec (a bias
  need's u0 weight folded into `u0.bias`); the `recent_<family>` rows; the
  extra feature weights (`ln util`, `util missing`, `slot 0` .. `slot 7`);
  per-item b keyed by **the plugin that owns the FormID's load-order index +
  local FormID** (`LookupForm(local, plugin)` rebuilds it); the curves of
  `--curve` (a curve's need is re-read through it before the fit, so θ
  matches it).
- Items are keyed through `hg dump all`'s CSV (`--forms`; default
  `Huginn_All.csv` beside the v3 file). Its `plugin` is the defining plugin
  (`GetFile(0)`); `bootstrap.index_owners` maps each load-order index to its
  owner, so a record a plugin injects into a master's FormID space is keyed
  by the master (LoreRim's one case: `FE97B053`, `BOOB - Requiem.esp` in
  `BOOB.esp`). Dynamic (FF) forms, forms the dump lacks, forms at an index
  whose owner the dump cannot tell, and forms whose catalog kind (any item)
  or logged name (picked items) differs from the dump's are dropped and
  counted (`items_dropped`): run `hg dump all` on the load order the log was
  written with. That drops the wrong keys these checks can see, not all: a
  never-picked item whose kind matches by chance still gets one, so R8's
  reader cross-checks the resolved form's kind and name (the format doc).
- Refused: split and latest-caps specs (diagnostics), specs without θ (the
  baselines), the `ctx` and `cheap` features (they read the old engine's
  context weights; since 0.23.54 the exported `learn`, `mults` and `learner`
  features read the v2 log too), a bias need with presence + strength.
- `source.builds` is [oldest, newest] by version, two builds of one version
  ordered by when they were logged.
- The default spec is `theta + b + recent_<family>`; pass the one R6's
  yardstick chose. The learner features (`learn`, `mults`, `learner`) export
  (0.23.54; the v2 log is loaded for them); `ctx` and `cheap` do not.
- `--hold-needs NEED ...` (0.23.54) holds those needs' θ rows (and their
  strength block) at the prior centre θ0: for a need the log misreads. The R6
  bootstrap holds `loadout_two_handed`, which every log before 0.23.51 turned on
  for the quarterstaff (below); the file names it in `source.held_needs`.
- The need scope (0.24.44) is not a flag: a need whose `scope` reads `obvious`
  in `needs.csv` (today `lock_in_crosshair` and, since 0.24.46, `weapon_charge_deficit`) has its θ weights off its obvious
  pairs left out of the score, the gradient and the information, held at 0 and
  written 0 (`fitlib.scope_reach`), as the game leaves them out
  (`core/NeedScope.h`, which reads the same column through `NeedIds.h`).
  Without it a refit learned the lock on `timing_instant`, `delivery_self` and
  `school_alteration` again.
- `--provenance JSON` (0.23.54) writes a JSON object as the file's
  `provenance`: how the spec was chosen (the data and its digests, the
  yardstick, the gate). Informational; the reader never checks it.

### synth.py -- rule-labelled synthetic decisions

Labels some moments with rules where the log has too few picks, such as fortify and
resist potions, poisons and cures. The rules live in
`docs/architecture/9-data/buff-scenarios.csv`, one scenario per row: a condition on the
need vector, the potions or poisons to insert, the label, and a budget in pseudo-picks.
`synth.py` finds the real moments, from any character, where the condition holds. Into each
it inserts pure potions or poisons from the fresh dump, using the item's cap from the log
(builds 0.24.30 and later) when it has the same specific columns, and the dump's cap
otherwise. It labels each moment `pick:<role>` or `real` (the real pick stays the pick), and
weights the decisions so a scenario adds up to its budget (each one at most `--max-weight`,
default 1). It is seeded and deterministic. It also writes the cross-feature
`skill_matches_hand`, which the game does not compute yet: 1 when a fortify-skill potion's
specific column is the skill of a hand in use (`HAND_SKILL` in synth.py).

```sh
python <repo>/tools/fit/synth.py --dump <SKSE>/Huginn_All.csv   # after v3load.py -> synth.pkl, synth_report.txt
HUGINN_FIT_SYNTH=synth.pkl python <repo>/tools/fit/cv.py picks  # any script: common.load() merges it
```

Without `HUGINN_FIT_SYNTH` nothing changes: `build()` adds no key, and the arrays, the
loss, the folds, the online chunks and the data key are bit-identical to the code before
synth (tested in `test_fit.py` `SyntheticDecisions`, and checked against the committed
fitlib on a real log). With it, `fitlib` multiplies each synthetic decision's
log-likelihood by its weight. A synthetic decision has no outside option and no menu cost,
reads no b, and moves no b.

**The honest gate never sees them.** Synthetic decisions are trained on and never
evaluated. `cv_results` returns a stub for them, `online_chunks` never tests them,
`launch_folds` deals only the real launches (a launch with only synthetic decisions is in
every training set), A\*'s temperature ignores them, and the metrics skip them. A gate
number with synthetic data merged is still a number on real picks only.

With synthetic data merged the fit reads the weight bounds by default (next section): the
rules' "family x situation weights 0" and "buff weights >= 0" are enforced there, not in the
data. `export.py` with synthetic data merged writes a `skill_matches_hand` column the game does
not read until `core/CrossFeatures.h` has it. Tests: `python tools/fit/test_synth.py`.

### bounds.csv -- weight bounds (2026-12-06)

The buff-pairs design: `skill_matches_hand` carries the fight-timing lift for skill and combat
buffs, the family columns that lift every potion of a family alike are held at 0, and a buff
weight is never negative ("a buff is worth something or nothing, never minus": the ReLU effect
without a clip). `bounds.csv`, beside the scripts, is the one table: `need, column, lower, upper,
why`, one rule per row.

- **Patterns.** `need` and `column` are fnmatch globs. The need is a θ row's name without its
  `@...` suffix, so `*` covers every need, its split copies (`need@0.23.51`) and the bias need
  (`(bias)`). The column is matched without its `~strength` suffix, so the presence + strength
  block is bounded as its presence column. An empty `lower` / `upper` is no bound. A weight
  several rules match takes their intersection (row order does not matter); contradicting rules
  are refused. A row whose `need` starts with `#` is a comment.
- **Never the recent rows** (2026-12-07). A `recent_<family>@<tau>` row is never bounded, whatever
  the glob (`fitlib.theta_bounds` skips names starting `recent_`; the game's matcher reads its
  theta rows only; `bounds.csv` says so in its comment row): its weights say what another use of a
  family just used is worth, and "just drank one, a second is worth less" is a negative weight on
  a buff column too. Until then `*` matched them, and the game's clamp of the shipped bootstrap
  moved 2,468 means (theta 1,399, recent 1,069); now 1,399.
- **Shipped rules.** Pinned at 0 (`lower = upper = 0`) on every row: the family columns
  `fortify_skill`, `fortify_combat`, `fortify_vital` (review 2026-12-06, section 0:
  combat_onset / boss_fight / loadout_staff / magicka_burn x fortify_skill, in_combat x
  fortify_combat, combat_onset / boss_fight x fortify_vital). Lower bound 0: every
  `fortify_skill_*`, `fortify_combat_*`, `fortify_vital_*`, `regen_*` column, `skill_matches_hand`,
  and the `regen` family. `regen` is bounded, not pinned: `regen_suppressed` (any Damage Health,
  Magicka or Stamina Regen debuff) pairs only the family, no cross-feature replaces it, and the
  review does not flag it. Nothing else is bounded (resists, cures, restores, poisons, the
  `weaken_regen_*` harms are free).
- **No pair in `buff-scenarios.csv` is meant negative.** Its `real` scenarios (MM_marksman_far,
  MM_block_noshield, MM_unarmed_quarterstaff, CA_staff, CA_town_buffs, MF_*) push an inserted
  buff below the real pick, which a free fit does with a negative weight and the bounded fit
  with 0. The resist, cure and poison scenarios label columns that are not bounded.
- **The prior.** A prior centre outside its bounds is clipped into them. A pinned weight is
  held like a scoped one (`Model.fixed`: no gradient, no prior term) at 0, and an obvious pair
  it pins is withdrawn: its prior sd becomes `sigma_dense`, so `export.py` writes it as 0 with an
  ordinary dense precision (1 / 0.3^2), and names the bounds in `source.bounds` (the rules, the
  weights pinned and bounded, how many sit on their bound, the least bounded weight). The game
  agrees (2026-12-07): on load it sets every pinned weight's variance to the same prior,
  `core/WeightBounds.h` `kPinnedVar`, from `FitPrior::kSigmaDense`, which
  `tools/fit/make_weight_bounds.py` generates from `Model`'s `sig_dense` default here; so a
  bootstrap fitted without the bounds (the shipped one: the seven family weights that carried
  the lift had variance 0.83 - 0.98) still enters sd with the prior's 0.09 once pinned.
- **The optimiser.** `fitlib.lbfgs(..., bounds=(lb, ub))` (`Model.box()`) runs `lbfgs_box`, a
  projected L-BFGS: the coordinates on a bound whose gradient points out of the box (and the
  held ones) are kept still, the two-loop direction is computed on the rest, the step is
  projected on the box with Armijo on the projected step, and the stop is lbfgs's with the
  projected gradient. `bounds=None` is the unchanged unbounded loop.
- **The switch.** `HUGINN_FIT_BOUNDS = auto | on | off` (any script; default `auto`). `auto` reads
  the bounds when synthetic decisions are merged (`HUGINN_FIT_SYNTH`) and not otherwise: a fit
  of the log alone stays bit-identical to the fit before the bounds (the R6 numbers, the shipped
  bootstrap; checked against the committed fitlib on the 2026-12-06 logs: the same p and the
  same CV results, with and without synthetic data and `off`), while a fit with the rule-labelled
  data gets the shape the rules assume. `on` / `off` force it; `Model(bounds=...)` overrides the
  variable. With the bounds read, `fitlib.data_key` covers the rules, so the honest.py and cv.py
  caches refit.
- **In the game** (0.24.60, `[Learning] bWeightBounds`): the same `bounds.csv`, generated into
  `src/core/WeightBoundRules.h` by `tools/fit/make_weight_bounds.py` (`--check`); the load clamps
  the bootstrap and a save's weights once, the online update holds a pinned weight and projects
  a bounded mean (`core/WeightBounds.h`, `core/ChoiceUpdate.h`).

A smoke fit (2026-12-06, the latest 2 log files, 231 real picks, 2,059 synthetic decisions of
weight 858; `theta + b + recent_<family>`): free, the synthetic data drive in_combat x
fortify_skill to -0.53, in_combat x fortify_combat to -0.64 and loadout_destruction x
fortify_skill_destruction to -1.31 (2,016 of 4,590 bounded weights below 0); bounded, the three
families read 0 on every row, the least bounded weight is 0, and combat_onset x
`skill_matches_hand` is +1.65. In-sample hit@8 on the real picks: 0.758 real only, 0.844 with
synthetic data free, 0.831 bounded.

Tests: `test_fit.py` `Bounds` (the shipped table, the rules, the recent rows never bounded, the
switch, the prior, a fit that holds its bounds where a free one does not, the gradient on the
free parameters, lbfgs_box against the exact optimum of box-constrained quadratics, off changes
nothing, the export: a pinned weight's precision the dense prior's, the recent rows fitted) and
`test_synth.py` (on by default once synthetic decisions are merged).

### missed.py -- missed opportunities (a prototype, 2026-12-07)

The learner trains on picks only; a need episode that ends with nothing used is logged and never
trained on. `HUGINN_FIT_MISSED=<w>` (any script; `common.load()` merges after synth.py's) turns
each such episode into one weak "not this" on theta. Unset, empty or 0: nothing is merged, and
the dataset, the loss, the folds, the online chunks and the fit are bit-identical to the code
before it (checked on the 2026-12-07 logs: every array of `build()` and a fit's p since 0.24.34;
tested in `test_missed.py`). The same commit fixes `build()` on logs that straddle a
`CAP_MEANING_CHANGES` version (0.24.34): the warning's loop reused the name `cols`, so the dataset
came back with the three restore columns as its column names, `recent_<family>` was read from
them, and `Model` failed in `scope_reach`; every array but `REC` was right.

- **Which episodes.** One whose every stretch wrote a `nothing` record (its `end` record and,
  since 0.23.51, a `lap` record for each earlier stretch); answered in any stretch, it is not
  missed. It is placed at the end record's seq, so the online replay learns it only once the
  episode is over.
- **The choice set.** The rows of the episode's onset context (the lap-0 record's: "a need
  started while the page showed an answer", the game's opportunity) that are on a key (`shown`),
  not in use (`equipped`), and answer the need: cap(i) > 0 on a positive obvious pair of it. None:
  no decision.
- **The situation.** The need alone, at its onset value: the evidence moves theta[need][.] and
  no other need's row, so an item kept on a key while its own need is off (a heal potion at full
  health) is not touched. No recent_<family>, no b, no menu cost, no row features.
- **The outcome.** The outside option at a fixed utility, `HUGINN_FIT_MISSED_U0` (default 0:
  "nothing" is worth what an item the need does not lift is), never a parameter (`U0M`).
- **The weight.** `w` per episode (a real pick weighs 1), capped at 1.
- Like synth.py's decisions they are `SYN` (trained on, never evaluated: the honest gate reads
  real picks only), `W` and `BOFF`; `MISSED` marks them, so the weight bounds' `auto` still
  follows synth.py's decisions only. Their rows add no item (b's layout is the one without them).
  `Model.loss` fits the other decisions with the unchanged code on the dataset without them and
  the missed ones through a compact path (their few rows), so a fit with 16,000 of them costs
  about 1.6 times one without. `Model.info` leaves them out. `export.py` with the variable set
  would export theta fitted with them; the game's online update has no such step yet (a picks
  bootstrap carries no outside option), so it is a study switch, not a shipping one.

The study that tried it: `analysis/2026-12-07/missed/` (its scripts; the results are in the commit that added them).

### run_full.sh -- the whole pipeline

`bash tools/fit/run_full.sh <work dir> [--char ID] [--skse DIR] [--spec NAME] [--stop-after N] [--dry-run]`

Every selection log in `<SKSE>` (the rotated parts oldest first, then the current file), at
Idle priority (the shell sets its own priority class; the processes it starts inherit it):
v3load `--list`, v3load, synth.py (from every log: all characters' moments), the audits on the
log alone, then with `HUGINN_FIT_SYNTH=synth.pkl` and `HUGINN_FIT_BOUNDS=on`: cv.py picks,
pairs, drift, gradcheck, curve, honest.py (the four default specs in parallel, then one run
combining their caches) and export.py, which writes `<work dir>/bootstrap.json`: a scratch file,
never `configs/`. Each step logs to `run_full_<NN>_<name>.log` with its time. A work directory
inside the repository is refused. `--dry-run` prints the commands; `--stop-after 1` runs the
listing only (196 s on the 2026-12-06 logs: 35,037 decisions, the mage's 3,620 picks). The
whole run is not measured: inferred several hours (cv picks one to three, honest two to five).
The R6 fit is one character's: `--char FEFD1B039AC78799`.

### The GPU (HUGINN_FIT_GPU, 2026-12-11)

`HUGINN_FIT_GPU = off | on | auto` (any script; default `off`). With `on` (or `auto` and CuPy
working) every fit hands lbfgs `Model.objective`, a `DeviceLoss`: the loss's data term and its
gradient on the GPU through CuPy (`pip install cupy-cuda12x`), S's arrays copied to the device
once per fit; the priors, the optimiser, `evaluate` and everything else stay on the host. The
same float64 arithmetic as `Model.loss`, with the sums in a fixed order (three CUDA kernels in
`fitlib._DEVICE_KERNELS`; `cupy.bincount` adds with atomics, so its last bits vary), so a fit
is deterministic: the same inputs give the same bits. A dataset with missed opportunities
(missed.py) stays on the host. `on` without CuPy is an error; `auto` falls back.

Checked on the 2026-12-11 logs (8,779 decisions, R 319, 12,067 caps, J 251): the loss and
gradient agree with the host's to 1e-13 relative (`DeviceLossMatchesHost` in test_fit.py checks
every model part on a small dataset); one loss and gradient takes 6 to 14 ms on an RTX 5090
against about 1 s on the host; export.py's fit (maxiter 400) reaches the same posterior
(10754.85) in 261 iterations against the host's 249, the weights apart by the optimiser's
stopping slack (theta median 1e-6, largest 0.003; b largest 7.5e-4 on a spread of 0.26).
run_full.sh with `HUGINN_FIT_GPU=on`, the whole run in about an hour: cv picks 559 s (the host:
about 30 min per theta spec, some 9 h for the step), drift 108 s, curve 990 s, honest 1,285 s
(812 refits per spec, four specs in parallel), export 40 s.

Two settings matter with several processes on the host and the card, and run_full.sh defaults
both when `HUGINN_FIT_GPU` is on or auto (a value already set is kept): `OPENBLAS_NUM_THREADS=1`
(the host's part is then small matrix products, and 16 OpenBLAS threads per process at Idle
priority stalled them: an honest refit spent 4.5 s in `evaluate` on five test picks, 3 to 10
times the whole refit without) and `CUPY_GPU_MEMORY_LIMIT=22%` (each process's CuPy memory
pool keeps freed blocks of every size it saw; honest's four processes grew theirs to the card's
32 GB, 11 GB spilled into shared system memory on Windows and the refits slowed tenfold; at the
cap the pool frees its cached blocks instead).

### Tests

`python tools/fit/test_fit.py` (numpy; exit 0 = pass): the loader's multi-file
read, `--char` and `--list`, new need ids and unknown fields (and older records
without them), the build segmentation and `recent_<family>`, the folds (no launch
in two folds, deterministic), the A\* temperature and the pooled yardstick; and
(0.23.52) the online schedule (each test chunk trained on exactly its past,
chunks of N picks inside one launch, no fit on no picks), no future leak (the
online results and A\*'s page temperature before the last launch do not change
when its choices do), `cv_results` against the former fold loop, R6's gate, the
curve (the plugin's logistic, the pair-only mask held exactly, a known centre
recovered, a tight prior held), the bootstrap format (the golden files are the
writer's output and validate; the reader rules reject broken documents; item
keys for full, light and dynamic forms, keyed by the index owner for an
injected record, an index of unknown owner not keyed; the form map's CSV), the
export (θ, b and κ round-trip; kind and name mismatches dropped; three
outcomes, recent and the strength block; the file read back as JSON and scored
by an independent reader that follows the format doc, cross-features and slot
features included, against `Model.scores` for graded + recent + features,
presence + strength with three outcomes, and a bias need with three outcomes;
the refusals; `source.builds`; a log end to end), `fitlib.data_key`, and
`honest.py` and `curve.py` end to end on a tiny log (the report; the caches
reused, and refitted for another `--maxiter` or a rebuilt `v3.pkl`; cv.py's
pickle reused only at the same key and maxiter; the curve file fed to
export.py). `--write-golden` rewrites
`tests/core/fixtures/bootstrap/` after a deliberate format change.

## The scripts

| Script | What it does |
|---|---|
| `v3load.py` | Reads the v3 file(s) into a compact pickle (several files in order, one character with `--char`, a listing with `--list`): columns, needs and cross-features mapped by name across heads (the 0.23.16, 0.23.19, 0.23.30 and 0.23.46 schema additions), the row columns past the tenth by the head's names (`fb`, `cr`; None on older rows), caps de-duplicated by content, contexts and decisions joined. Records the source path (for the v2 log). |
| `common.py` | Shared: the work directory, `load()` (v3.pkl with each decision's rows and chosen row), the row and flag constants, `v2_path()`. |
| `fitlib.py` | The dataset builder (with build segmentation, `recent_<family>` and the logged curve inputs `IN`), doc 9's conditional logit (θ need × effect, per-item b, menu cost κ, optional outside option u0, optional held θ weights, the weight bounds of `bounds.csv`), the baselines and variants, an L-BFGS optimiser and its projected variant for the bounds, the folds by launch and the online schedule, A\* and the yardstick, R6's gate. |
| `inspect_heads.py` | Every head of the file and what changed between consecutive ones. |
| `audit.py` | Counts per launch and build, context joins, duplicates, every need's range and firing rate, curve inputs (present, sentinel), effect columns ever used. |
| `sensors.py` | Sensor sanity: curve output against input, target family against race, flicker, darkness, step needs that stay on, items missing from the catalog. |
| `sensors2.py` | Follow-ups: curve changes between builds, target families against the player's own summons, the names of forms missing from the catalog. |
| `evidence.py` | Per need: picks with the need active, and how often the chosen item answers it (an obvious pair). |
| `cv.py` | Cross-validation by launch (grouped 10-fold; leave-one-out with `--loo`) of the model and its baselines (`picks`, `three` outcomes, `sens`itivity), and the yardstick against A\*. |
| `pairs.py` | Paired differences (model − baseline) with launch-bootstrap intervals, from `cv_picks.pkl`. |
| `drift.py` | Fit on every launch: θ's drift from θ0 with its information, the u0 need weights, evidence per obvious pair. |
| `gradcheck.py` | fitlib's analytic gradient against finite differences on the free parameters (a bounded spec too), and one full loss evaluation's time. |
| `honest.py` | The honest yardstick: the online (train-on-past) replay beside grouped CV on the same decisions, the yardstick for each, R6's gate. |
| `curve.py` | The encumbrance curve fit from the carry-weight picks, from the documented prior; writes the `[Needs]` line and `curve_<need>.json`. |
| `export.py` | Fits a spec on every decision and writes the R8 bootstrap file (θ, u0, κ, recent, features, b by plugin + local FormID, curves). |
| `synth.py` | Rule-labelled synthetic decisions from `buff-scenarios.csv`, the log and the dump (`synth.pkl`); merged by `common.load()` when `HUGINN_FIT_SYNTH` names it. Trained on, never evaluated. |
| `bounds.csv` | The weight bounds: buff family columns pinned at 0, buff weights >= 0 (read with synthetic data merged, or `HUGINN_FIT_BOUNDS=on`). |
| `run_full.sh` | The whole pipeline on every log, with synthetic data and the bounds, at Idle priority, to a scratch `bootstrap.json`. |
| `bootstrap.py` | The bootstrap format, version 1: document, deterministic text, validation, item keys. No numpy. |
| `test_fit.py` | The tests above. |
| `test_synth.py` | synth.py's tests: the scenario file, `skill_matches_hand`, the budget, determinism, the labels, the merge and fitlib's reading. |
| `missed.py` | Missed-opportunity decisions from the log's unanswered need episodes; merged by `common.load()` when `HUGINN_FIT_MISSED` is a weight > 0. Theta only, trained on, never evaluated. |
| `test_missed.py` | missed.py's tests: off changes nothing, the episodes, the need alone, the real arrays and folds unchanged, never evaluated, the bounds' auto, the compact loss against a reference and finite differences. |

## Reading logs written by 0.23.55 and later

This means rewrite-r8's 0.23.55 (R8.1) and later. engine-rewrite's 0.23.55 is the lap clock build (#224), which has none of the changes below; `head.build` names the build and its git sha.

- The head's `filters` gains four names after `truncated` (R8.1, `core/FilterReason.h`):
  `no_follower` (a spell or scroll for someone else, no follower near), `no_workstation`
  (fortify apparel with no station up for a craft it fortifies), `not_dark` (a torch while
  darkness does not apply) and `favorite_suppressed` (a favourite under
  `sFavoritesMode = Suppress`). `v3load.py` and `tools/replay` read `fb` by the head's own
  list, so older files read the same. 0.24.64 appends `skill_not_in_hand` (armour
  that fortifies a skill the player can hold, none of those in hand; also armour it took
  off and not due back, and a shield whose hand is busy). 0.24.71 appends
  `weapon_poisoned` (a poison while the weapon carries another; the coat's own stays).
- Behaviour change in the same build: those items were eligible rows with floor `ctx` (or,
  for Suppress, `suppressed`) and are now filter drops (`fb` set, not eligible). A spell for
  others at context weight 0 can no longer be raised by the cold start (`cold`). The floor
  `suppressed` is no longer written. The active-buff filters let their item through in the
  buff's last `fRefreshPriorSec` seconds (default 5), so a covered item can be eligible with
  `covered` > 0. Segment by build before pooling eligibility or floors across 0.23.55.

## Reading logs written by 0.23.46 and later

- Rows have two more columns, named by the head's `row` list: `fb` (`filtered_by`, the candidate
  filter that dropped a row that is not `eligible`, by name from the head's `filters`) and `cr`
  (the remaining seconds behind `covered`, -1 = no timer). `v3load.py` puts them at `FB` and `CR`
  (`common.py`) as a name and a float; rows written before 0.23.46 read `None` for both. Re-run
  `v3load.py` after updating: an older `v3.pkl` has 10-field rows.
- The cross-features end with `covered` (0..1, mapped by name like the others): how much of the
  item's effect is already up on the player, with doc 11's refresh prior applied
  (`covered / left(cr)` undoes it; `core/Coverage.h`). Absent from older rows (read 0).
  It is not an effect column, so `fitlib.build` keeps it out of `X`/`xcol` and returns it as
  `COV` (decisions x rows); no model term reads it yet.
- Contexts carry `summon` (`n`, `limit`, `act`): the summon count, the perk limit, and every
  commanded actor with its source spell, kind (summon / reanimate / other) and timer. `None` in
  `v3load.py`'s context dict before 0.23.46.
- Behaviour change in the same build: the summon filter compares the summon count with the limit
  (the Twin Souls bug), so with a limit above 1 summon spells stay eligible until the limit is
  reached. Segment by build before pooling summon eligibility across 0.23.46.
- `filtered_by` is the shadow fit's input (doc 11 step 6): the active-buff reasons (`invisibility`,
  `muffle`, `armor`, `summon_limit`, `warming`, `waterbreathing`, `resist`) are the covered drops.

## Reading logs written by 0.23.41 and later

- The head carries `curves` (the `[Needs]` curve of every need); `tools/replay/replay.py`'s
  `head_curves(head)` reads it. Older heads used their build's `needs.csv` defaults.
- `enemy_count` and `surrounded` take raw counts from 0.23.41 (were `/ 6` and `/ 3`),
  with linear curves; `boss_fight` reads 0 for the sensor's NEVER. Segment by build
  (or by the head's curves) before pooling inputs across 0.23.41.
- Contexts carry `env` (interior, game hour, open daylight, raw light) for the darkness need.
- Dead hostiles and the player's own summons stop counting in 0.23.41, so `enemy_count`,
  `surrounded`, the target families and `boss_fight` shift between builds.
- Three needs change meaning at 0.23.41 with the same input names: `follower_present` counts
  the player's own summons and thralls (it read teammates only), `regen_suppressed` drops
  zero-magnitude placeholder effects, and `darkness` reads the held light (`core/LightHold.h`:
  5 s darker / 3 s lighter) instead of each tick's reading.
- So segment by build (the head's `build`) before pooling any of these across 0.23.41.

## Reading logs written before 0.23.51

Every log that existed when 0.23.51 shipped (the R6 rehearsal's and the mage's,
2026-10-15..28) was written before it, and still carries both defects 0.23.51
fixed ([schema, Laps](../../docs/architecture/9-selection-log-v3.md#laps);
`core/WeaponLoadout.h`):

- **No laps.** A persistent need (`hunger`, `thirst`, `diseased`, `cold`,
  `warmth_deficit`, `fatigue`) wrote no `nothing` record for its own episodes:
  0 of the mage's 14,014 (all three files to 2026-10-29). They still appear in
  `nothing` contexts: u0 = θ_out · n reads the whole need vector of the
  record's context (`Model.scores`), and that context is the onset of another
  need's episode, with whatever persistent need is on then. What old data lacks
  is a sample of the time a persistent need stays on: its `nothing` records
  sit where other needs start. The bias that leaves is mild and mixed. On at
  >= 0.5, at picks / at `nothing` (1,908 / 14,014): hunger 8.8% / 7.3%, thirst
  6.7% / 5.0%, diseased 11.8% / 10.5%, warmth_deficit 7.8% / 5.5%, fatigue
  0.5% / 0.7%, and cold the other way, 0.2% / 2.2%. `--laps` cannot help: there
  are no lap records to keep.
- **The quarterstaff read as two-handed.** `loadout_two_handed` is on whenever
  the Staff of Wandering Stars is in hand (in 3,991 of the 4,706 old contexts
  with it on, the equipped weapon row is FECCC01D or FECCF01D), and
  `loadout_quarterstaff` reads 0 (it did not exist). v3load does not backfill
  it: the log holds no keywords, the staff's cap reads `weapon_type_warhammer`
  like any warhammer's, and a light plugin's FormID moves with the load order.

So for the `three` group:

- **`--since 0.23.51`** when there is enough new data: no bias, nothing to undo.
- **Or `--split-at 0.23.51`** with the `split` specs. `fitlib.BUILD_SPLIT_NEEDS`
  (the default `--split-needs`) holds these seven needs (`fitlib.LAP_SPLIT_NEEDS`), so
  each gets one column for the old segment, which takes the old sampling (and the
  old quarterstaff reading), and one for 0.23.51 and later, which is the one to
  read. Add `0.23.41` to the cuts (`--split-at 0.23.41 0.23.51`) when the data
  reaches back before it.
- Not a plain fit over all the files. For `loadout_two_handed` the old
  quarterstaff reading is a real error, and in a pooled fit its weight is the
  old data's share (~45 h against whatever is new). For the persistent needs
  the old bias is small (the rates above differ by 1-2 points), but a pooled
  column mixes two ways of sampling `nothing` and cannot say which one it
  learned; the split costs one column per need and shows how far the two
  segments differ.

The `picks` group reads no `nothing` record; there only `loadout_two_handed` is
affected, and the same split applies.

## Logs from 0.24.17 on: engine B live, D2 in shadow

From 0.24.17 the live engine is B (`[Scoring] bLegacyLearnFeature = 0`), and with
`bShadowLegacy = 1` the legacy pass still runs for the D2 shadow, so `util`, the
`scored` flag, `fl` and the old parts are set on B's rows as under D2. A fit of
**D2** reads them as before (fitlib.build derives util missing and ln learn mult
from `util` and the old parts: right for D2, what the old floors kept). A fit of
**B** must read the feature the live score read, the `lm` / `um` columns (0 / 1
on every row under B), not `util`: the row feature `learn_live` (0.24.19), in
the cv.py spec `theta + b + recent + learn mult as the live score read it
(lm/um, B)`, which export.py exports like the D2 spec (the same two weights,
`ln learn mult` and `util missing`). No row needs telling apart by engine: `lm`
/ `um` are what the choice score read, on every row since 0.23.56 (in shadow
then, live from 0.24.0): D2's values under engine A, 0 / 1 under B, whichever
way the switch stood. A row logged before 0.23.56 has none and reads as
`learn`. On logs from B alone the
two columns read 0 / 1 on nearly every row, and a constant cancels within a
choice set, so their weights stay near the prior; they matter when the data
spans both engines. The shadow's own columns (`amu ar br ak bk`) were for
tools/shadow/shadow_compare.py (retired with the shadow, 0.24.57); no fit reads
them, and no script reads `amu`, the head's `bootstrap` object or
`refreshPriorSec`.

## Version 4 (0.24.57)

The old engine (D2) retired in 0.24.57, and the log's head writes version 4:
the row columns `util`, `est`..`wu`, `lm`, `um` and `amu`..`bk`, the `scored`
flag, the head's `floors`, a context's `old` and a decision's `rid` are gone.
`v3load.py` and `tools/replay` read every row column by the head's `row` names,
so version 3 and version 4 files (and a run across the update, one of each)
read alike: a v4 row's tuple keeps its shape, with `UTIL`, `OLD` (but for the
hotkey `hk`) and `SHADOW_A` None and `lm` / `um` None in `SHADOW`. What the
fit trains on (the need vector, cap(i), the cross-features, the flags, the
outcome) is unchanged; on v4 rows the `learn` / `learn_live` features read
NaN, as on rows logged before them. The fit still reads the old v2 log
(`Huginn_Selections.jsonl`) for its baselines; 0.24.57 stopped writing it.

## The v2 log from 0.24.0 to 0.24.18: dropped rows

From R8.3 (0.24.0) the v2 log (`Huginn_Selections.jsonl`) wrote every ranked
candidate into a record's `cands`, the ones the old floors dropped with the
default breakdown (`util`, `ctx`, `corr` and the learner's parts 0, `potion`
and `fav` 1). `fitlib.load_v2` and `tools/replay` read "in `cands`" as "the old
engine scored it", so those rows gave a zero context weight (the `ctx` and
`cheap` baselines) and a zero learner state that hid the carried-forward one
(`learner`, L1). From 0.24.19 the writer logs only the rows the floors kept, as
before 0.24.0. A v2 record names no build, so both readers skip the rows by
their values (`fitlib.v2_unscored`; `replay.v2_unscored` until 0.24.57 retired
tools/replay's v2 path): `util`, `ctx` and
`corr` all 0. `corr` is a multiplier the old scorer starts at 1, so no row it
scored reads 0 and no record of another build loses a row.

## R8.2: replay equivalence (`export_scores.py`, 0.23.56)

`export_scores.py` writes fitlib's per-row logits under a bootstrap file
(fitlib.Model.scores with p built from the document: theta by name, the pairs it
lacks at the effects.csv prior, the recent rows appended as needs, b per form
through the form map, kappa, the spec's feature weights; the curve needs re-read
through the file's curves; theta_covered 0). The C++ core reproduces them
(`tests/core/ChoiceReplayTests.cpp`). Since 0.24.57 the build gives every row
what engine B gave it (`ln learn mult` 0, `util missing` 1): the test moves
fitlib's numbers by the D2 spec's `w(ln learn mult) x lm + w(util missing) x
(um - 1)` per row before comparing, and the `--compare` output of a real log
reads the same way.

```sh
python export_scores.py --synthetic --write-fixture      # the checked-in fixture (tests/core/fixtures/choice/)
python export_scores.py --until 0.23.44                  # after v3load.py --char <id>: the real log, to the work dir
HUGINN_REPLAY_FIXTURE=<work>/replay_scores.jsonl HUGINN_REPLAY_OUT=<work>/replay_cpp.jsonl \
    <build>/tests/Release/huginn_core_tests.exe -tc="choice?replay*"
python export_scores.py --compare <work>/replay_cpp.jsonl <work>/replay_scores.jsonl
```

`test_fit.py` (ReplayEquivalence) fails when the checked-in fixture is not what
`--synthetic` writes now: a change to fitlib's model, the synthetic log or the
shipped bootstrap regenerates it with `--write-fixture`.
