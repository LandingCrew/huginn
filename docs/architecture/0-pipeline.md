# The recommendation pipeline

How Huginn decides what to put on the keys, from one game tick to the widget.

## In short

Ten times a second, Huginn reads the game: the player's health, the enemies nearby, the ground ahead, the inventory.
Most of the time nothing important has changed, so it does nothing.
When something has changed, it runs the *pipeline*: it gathers everything the player could use, drops what cannot help right now, scores the rest, and places the best items on the keys.
When the player picks one of them, the pick is used to adjust how future items are scored.

![The five stages of the pipeline: gather, filter, rank, place, show. The player's pick feeds a learning step that changes the ranking on the next run.](img/0-pipeline-stages.svg)

## When the pipeline runs

![One tick: the game calls Huginn, Huginn reads the world, then two yes-or-no gates decide whether the pipeline runs or nothing happens.](img/0-update-tick.svg)

Every 100 ms the game calls Huginn's update loop.
The loop starts by reading the world:

- the *state polls* read the player, the target, the surroundings and the inventory;
- the *need vector* is updated (nearly a hundred numbers, each saying how much the player needs something right now, such as health or light);
- picks the player made in the last moments are confirmed or dropped.

Nothing is read while the world is not loaded: during a loading screen, at the main menu, or while the player has no 3D model, which also happens when passing through a load door.[^teardown]

Running the whole pipeline every tick would be wasteful, so two gates stand in front of it.

**The outer gate** asks whether anything moved.
It lets the tick through when a sensor reported a change, when the page was switched, or when a *forced run* is due.
A forced run is due when something the sensors cannot see has changed:

- a fall or a dive underwater has just ended;
- a label is waiting to change back (the *reason hold*);
- the learner's weights changed after a pick;
- the need vector moved by a noticeable step;
- a fight is waiting to put a better item on a key (a *combat upsert*).

**The inner gate** takes a snapshot of the situation and compares it with the snapshot from the last run.
The snapshot covers the game-state buckets (health band, combat, enemy type and so on), the need vector, how close each vital is to an emergency, which buffs are about to run out, and the lock in the crosshair.[^lockhold]
If the snapshot matches, the run stops here.

A few situations always pass the inner gate, because the snapshot cannot describe them: a page switch, falling, being underwater, standing at a crafting station, and a forced run.

If the page is switched while a run is placing items, that run is thrown away and the next tick runs on the new page.
This keeps the keys, the caches and the widget showing the same page.

> **Known issue:** aiming at an ally, or an ally going down, wakes the outer gate but is not in the inner gate's snapshot.
> When that is the only change, the run can be skipped.
> See [audit A2](12-source-audit.md#a2-high-ally-gates-do-not-invalidate-the-inner-skip-gate).

**Where it lives:**
the loop and the outer gate are `OnUpdate` and `RunPipelineIfNeeded` in [`src/UpdateLoop.cpp`](../../src/UpdateLoop.cpp).
The inner gate is `CheckHashSkip`, and the list of forced runs is `NeedsForcedRun`, both in [`src/pipeline/PipelineCoordinator.cpp`](../../src/pipeline/PipelineCoordinator.cpp).
The need vector is `NeedMonitor` in [`src/needs/`](../../src/needs/).

## Stage 1: gather

The pipeline starts from everything the player could use right now:

- spells the player knows;
- potions, poisons and food in the inventory;
- scrolls;
- weapons and staves;
- ammunition;
- soul gems;
- torches, only in the dark;
- gear that boosts a crafting skill, only at the matching crafting station.

Each of these is a *candidate*.

**Where it lives:** `CandidateGenerator` in [`src/candidate/`](../../src/candidate/), which reads the registries (the lists of what the player knows and carries).

## Stage 2: filter

The filters remove candidates that cannot help in this moment.
A healing potion is dropped at full health.
A stoneskin spell is dropped while stoneskin is already running and has time left.
A third summon is dropped when the player can only hold two.

The filters run in this order:

1. **Basic checks:** the item is available, not already equipped, and its vital is not full.
2. **Hard gates:** rules that never bend. A torch is only offered in the dark, a heal-other spell only with a follower nearby, crafting gear only at the matching station, and skill gear only with a skill it fortifies in hand.
3. **Active buffs:** the effect is not already running with time to spare.
4. **Clean-up:** cooldowns, duplicates, the best set of resist potions, and the cheapest item of each kind that opens the lock in the crosshair.[^unlock]
5. **Truncation:** the list is cut to a fixed length.

The filters do not look at item names or hand-written categories.
They ask yes-or-no questions of each item's effects, such as "does it restore health?" or "is it for someone else?".
These questions are called *facets*, and their answers come from the effect catalog (next section).

Three different lists are easy to confuse:

- **held:** everything the player carries or knows;
- **eligible:** what survived the filters;
- **shown:** what actually reached a key.

The selection log records all three, so the learner can tell "not picked" from "never offered".

**Where it lives:** `CandidateFilters` in [`src/candidate/`](../../src/candidate/).
The facets are in [`src/effect/Facets.h`](../../src/effect/Facets.h) and [`src/core/CapFacets.h`](../../src/core/CapFacets.h).
The details are in [3-candidate-filtering.md](3-candidate-filtering.md).

## What Huginn knows about an item

To score an item, Huginn needs to know what it does, in numbers that can be compared across the whole load order.

The *effect catalog* stores this.
For every item, it records a row of numbers called the item's *capability*, written cap(i).
Each number is one *effect column* (`restore_health`, `resist_fire`, `damage_health_frost` and over 200 more) and says how strong the item is at that effect compared with every other item in the game.
A weak healing potion might score 0.2 on `restore_health`, and a grand one 0.95.

The catalog is built once, when the main menu first opens.
It covers the whole load order, because "strong" only means something compared with everything else.

The catalog's base numbers are what an item does on paper.
The *live values* add what it does for this character: perks, Fortify Restoration, skill levels, tempering.
A healing spell is graded by what it heals when this player casts it now.[^live]
Lookups prefer the live entry when there is one.

At run time, a few more numbers are worked out per item, called *cross-features*: whether it would overheal, how much charge is left, how many are in the stack, whether the ammo fits the bow, and how much of its effect is already running (*coverage*).

**Where it lives:** `EffectCatalog` and `LiveValues` in [`src/effect/`](../../src/effect/).
The effect columns are listed in [`9-data/effects.csv`](9-data/effects.csv).

## Stage 3: rank

Every candidate that survived the filters gets a score, written μ (the Greek letter mu).
Higher is better, and the score can be negative.

```text
v_j  = Σ_k  n_k · θ[k, j]   +   Σ_f  recent_f · θ_recent[f, j]

μ(i) = Σ_j  v_j · a_j(i)   +   b(i)   +   θ_covered · covered(i)
```

In plain words:

- **n_k** is need k from the need vector: how much the player needs it right now, from 0 to 1.
- **θ[k, j]** (theta) is a learned weight: how much meeting need k with effect column j is worth to this player.
- **recent_f** and **θ_recent** do the same for what the player used a moment ago, so a second cast of the same family can be scored up or down.
- **v_j** adds those together. It is "how much effect j is worth right now".
- **a_j(i)** is how strong item i is at effect j: its capability, plus the cross-features.
- **b(i)** is a learned bias for this one item: a habit, such as a favourite sword.
- **covered(i)** is how much of the item's effect is already running. Its weight θ_covered starts at −1 (`[Scoring] fCoveredPrior`), so a buff that is already up scores lower.

**A worked example.**
The player is at 25% health in a fight.
The need `health_deficit` reads 0.92.
The bootstrap's weight θ[`health_deficit`, `restore_health`] is about 4.2, so v for `restore_health` is 0.92 × 4.2 ≈ 3.9.
A strong healing potion with `restore_health` = 0.9 gets 3.9 × 0.9 ≈ 3.5 from that term.
A weak one with 0.3 gets about 1.2.
If the player always reaches for the weak potion anyway, its bias b grows until the two are close.

Some needs only count for the items that obviously answer them.
These are *scoped needs*: `lock_in_crosshair` only raises lockpicks, unlock spells and lockpicking boosts, and `weapon_charge_deficit` only raises filled soul gems.[^scoped]
For a scoped need, every other weight in its row is ignored by the score, by the label and by learning.

The starting weights come from the *bootstrap* file, `Huginn_Bootstrap.json`, which was fitted offline from logged play.
They are then learned during play (see [Learning from picks](#learning-from-picks)).

**One engine.**
The score above is the only ranking.
Until 0.24.57 Huginn also carried its previous scoring engine, which ran alongside for comparison; it was removed, and the score did not change.[^legacy]
If the bootstrap file is missing or broken, Huginn logs an error and reads the copy built into the DLL.

**Where it lives:** `RankOnChoice` in [`src/pipeline/PipelineCoordinator.cpp`](../../src/pipeline/PipelineCoordinator.cpp).
The arithmetic is in [`src/core/ChoiceScore.h`](../../src/core/ChoiceScore.h) and [`src/core/ChoiceLive.h`](../../src/core/ChoiceLive.h).
Scoped needs, and the hand needs that read no narcotic (0.24.69), are in [`src/core/NeedScope.h`](../../src/core/NeedScope.h).
The bootstrap format is in [9-bootstrap-format.md](9-bootstrap-format.md).

## Stage 4: place

A ranked list is not yet a set of keys.
Placing items decides which item goes on which key and keeps the keys steady enough to use without looking.

1. **Overrides come first.** An emergency, such as very low health, drowning or a badly hurt follower in a fight, can claim a key directly.[^follower]
2. **Each key has a class.** A key can be set to accept only, for example, healing or a melee weapon. The class is read from the item's facets.
3. **Class caps** stop one kind of item from filling every key.
4. **One wildcard key** per page shows an item the system is unsure about, to learn what the player thinks of it.
5. **The hold** keeps an item on its key unless a challenger beats it clearly, by more than the uncertainty in both scores. In a fight the rules are stricter, and the most wanted challenger goes first.[^combat]
6. **Remembrance:** when a key equips an item, the key remembers what the equip took off and offers it as "Swap Back".
7. **Home keys:** an item that drops off the page for a few seconds returns to its own key, not to whichever key is free.

**Where it lives:** `AllocateAndLock` in [`src/pipeline/PipelineCoordinator.cpp`](../../src/pipeline/PipelineCoordinator.cpp), with the parts in [`src/slot/`](../../src/slot/) and [`src/override/`](../../src/override/).
The details are in [5-slots.md](5-slots.md).

## Stage 5: show

Each shown item gets a short label saying why it is there, such as "Low HP".
A label is held for a moment, so it does not flicker between reasons.

The finished page goes to two displays: the Intuition widget on the HUD and the Wheeler wheel.

**Where it lives:** `DeriveDisplayLabels` and `PushDisplay` in [`src/pipeline/PipelineCoordinator.cpp`](../../src/pipeline/PipelineCoordinator.cpp), and the displays in [`src/display/`](../../src/display/).
The widget is described in [6-ui-ux.md](6-ui-ux.md).

## Learning from picks

A pick can come from a Huginn key, from Wheeler, or from the game's own menus.
The *selection tracker* waits until the equip or the drink actually happens before it counts the pick.

Each pick is written to the *selection log*, with the need vector, every shown and held item, their capabilities and why any were filtered out.

The *choice learner* then updates:

- the need × effect weights θ;
- the recent-use weights;
- the coverage weight θ_covered;
- the bias b of each item.

When the player picks two items in a row, the second is learned as a choice from what was left after the first.
A heal for someone else, picked while a teammate is hurt, only moves the weights of the `ally_injured` need.[^owned]
A moment where the player picked nothing is logged but not learned from.

Everything learned is saved in the save game's cosave, so it carries over between sessions.

**Where it lives:** `SelectionTracker` and `SelectionLogV3` in [`src/learning/`](../../src/learning/); the learner is `ChoiceLearner`, with the update arithmetic in [`src/core/ChoiceUpdate.h`](../../src/core/ChoiceUpdate.h).
The log format is in [9-selection-log-v3.md](9-selection-log-v3.md).

## Known issues

- **Ally changes can be skipped** by the inner gate: [audit A2](12-source-audit.md#a2-high-ally-gates-do-not-invalidate-the-inner-skip-gate).
- **An item's bias grows too confident** when several stacks of the same item are offered together: [audit A3](12-source-audit.md#a3-medium-shared-item-bias-precision-is-overcounted).
- **A pick loses which stack it was**, so two tempered copies of one sword count as one: [audit A4](12-source-audit.md#a4-medium-selection-attribution-loses-stack-identity).

The host tests cover the scoring arithmetic, the filters' questions, the placement maths and the log format.
They do not cover game-thread timing or whether both gates wake for every change; those need in-game checks.

[^teardown]: The player object stays in memory after quitting to the main menu, so "the player exists" is not enough. Reading the inventory during that teardown crashed the game in 2026-08 (PR #88).
[^lockhold]: Since 0.24.43 the snapshot uses the *held* lock level, which stays set for 5 s after the crosshair leaves a lock that can be picked. The end of the hold is then its own run.
[^unlock]: The cheapest-unlock rule arrived in 0.24.43. A staff without the charge for one cast is not counted (0.24.45), and a favourite counts even in Suppress mode (0.24.55).
[^live]: Live values arrived in 0.24.30. Since 0.24.34, restores are graded by how fast they heal, and the total and the heal per magicka have their own columns.
[^scoped]: `lock_in_crosshair` was scoped in 0.24.43 and `weapon_charge_deficit` in 0.24.46. The offline fit applies the same rule since 0.24.44.
[^legacy]: The current scorer replaced the old engine as the default in 0.24.17, and the old engine was removed in 0.24.57. Older docs and logs call the current scorer *engine B*, the old engine *engine A*, and its extra term *D2*; see the [glossary](GLOSSARY.md).
[^follower]: The follower heal override arrived in 0.24.37.
[^combat]: The most wanted challenger goes first since 0.24.41, and a fight gets one change per page at a time since 0.24.42.
[^owned]: This rule, the *owned columns*, arrived in 0.24.33.
