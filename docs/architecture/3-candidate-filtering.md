# Candidate Generation and Filtering

**Source audit: v0.24.32, 2026-11-18.** Sources:
[`CandidateTypes.h`](../../src/candidate/CandidateTypes.h),
[`CandidateGenerator.cpp`](../../src/candidate/CandidateGenerator.cpp),
[`CandidateFilters.cpp`](../../src/candidate/CandidateFilters.cpp) and
[`CandidateConfig.h`](../../src/candidate/CandidateConfig.h).
See [0-pipeline.md](0-pipeline.md) for ranking and feedback.

## 1. Sources and gathering

`SourceType` has **ten** values. `CandidateVariant` has **seven** alternatives.

| Source | Ordinal | Variant |
|---|---|---|
| Spell | 0 | `SpellCandidate` |
| Potion (including poison) | 1 | `ItemCandidate` |
| Scroll | 2 | `ScrollCandidate` |
| Weapon | 3 | `WeaponCandidate` |
| Ammo | 4 | `AmmoCandidate` |
| SoulGem | 5 | `ItemCandidate` |
| Food | 6 | `ItemCandidate` |
| Staff | 7 | `WeaponCandidate` |
| Apparel | 8 | `ApparelCandidate` |
| Torch | 9 | `TorchCandidate` |

Gather order is spells, potions/food, scrolls, weapons/staves, ammo, soul gems,
apparel, torches. No score is assigned by gather order, but truncation keeps
survivors in this order.

- Spells cache effective magicka cost from `CalculateMagickaCost(player)`.
- Soul-gem gathering offers filled gems, subject to `bEnableSoulGemRecharge`;
  the urgent recharge override has its own switch and selection path.
- Weapons and apparel can carry `ExtraUniqueID` to distinguish stacks.
- Apparel gathering excludes worn pieces. More importantly,
  `ApparelRegistry::ReconcileApparel` keeps only craft gear (fortifies Alchemy,
  Smithing or Enchanting) and, since 0.24.64, **skill gear**: a piece
  fortifying archery, one-handed, two-handed, block or one of the five magic
  schools ([`core/SkillGear.h`](../../src/core/SkillGear.h), read off the
  catalog's effect columns, so effect overrides and player enchantments
  count). The catalog and held decision-log rows cover more armour than the
  recommendation pool does.
- A piece is gathered only if it beats what is worn: craft gear by body slot,
  skill gear by biped slots (its magnitudes over the skills in hand, against
  the summed ones of every worn piece it would take off; plain armour counts
  0). Skill gear whose skill is not in hand is gathered for its drop reason.
  A shield is not offered for its skill, or put back, while the left hand holds
  a weapon, spell or torch, or a bow or two-hander is out: it would knock it out.
  At a station neither skill gear nor a put-back takes off a worn piece for
  that station's craft.
- **What skill gear took off is offered back** (0.24.64,
  [`core/GearPutBack.h`](../../src/core/GearPutBack.h)): when skill gear goes
  on, by any route, the armour that came off with it (biped slots overlap,
  within 1.5 s) is remembered, and is a candidate once none of the gear's
  skills has been in hand for 2 s. It ranks on its own μ. It ends when the gear
  comes off, the piece goes back on or leaves the inventory; skill gear
  replaced by skill gear hands on the plain piece under both (and gear for the
  same skills is not remembered itself). Pressing it is an undo and teaches
  nothing, also on a key that still shows it after the gear's weapon is drawn
  again (which drops it as `skill_not_in_hand` and frees the key). Plain copies
  of a piece that has its own uniqueID are not it. Session only:
  forgotten on a load and by `hg reset all`. Log: `[PutBack]`.
- Torches are a distinct source and variant, with equipped/count checks.

The implementation map's decision to admit **all carried armour** is still
unfulfilled; see [audit A5](12-source-audit.md#a5-medium-all-armour-candidates-were-decided-but-not-implemented).

## 2. Filter order

`ApplyAllFilters` moves survivors into its output buffer:

1. Type-specific visitor: availability/affordability, equipped status, full
   vitals, hard gates, active buffs/resists. Not every arm has every check.
2. Cooldown, using a snapshot of active cooldown keys.
3. Deduplication.
4. Picks over the survivors: greedy resist-potion selection, when configured
   (`resist_weaker`); and, with a pickable lock in the crosshair or held, the
   least unlock item of each kind that opens it (`unlock_overreach`, 0.24.43).
5. Truncation to `maxCandidatesAfterFilter` (default 500).

Drops carry `Core::Filter::Reason` for the decision log's `fb` field.
Remembrance can retain otherwise filtered items for its own hold; cooldown is
not bypassed by that mechanism.

### Visitor differences

Effect tests use `core/CapFacets.h` through `effect/Facets.h`, rather than legacy
classifier tags. An unmapped effect cannot fail an effect predicate, but normal
availability, equipped, cooldown and source-specific gates still apply.

| Variant | Availability/equipped | Full vitals | Other checks |
|---|---|---|---|
| Spell | Magicka policy; currently equipped spell | Health, magicka | Favourite, ally and lock gates; invisibility, muffle, armour, summon limit, warming; own active resist effects |
| Item | Positive count | Health, magicka, stamina; food exempt | A poison while the weapon carries another (`weapon_poisoned`); potion resist overlap, waterbreathing, invisibility |
| Scroll | Positive count | Health | Ally and lock gates; invisibility, muffle |
| Weapon/staff | No global equipped or count rejection | None | Favourite suppression; staff lock reach |
| Ammo | Positive count; not equipped | None | None in visitor |
| Apparel | Worn pieces excluded while gathering | None | Matching workstation, or a skill it fortifies in hand |
| Torch | Positive count; not equipped | None | Darkness |

The full-vital threshold is 99%. Spell and scroll restore-health checks exempt
`TargetsOthers` and `HealsOverTime`; the item arm and the spell's separate
restore-magicka check do not have those exemptions. Weapons' equipped skipping is a per-slot policy
(`bSkipEquipped`), rather than a global candidate filter.

The spell armour-buff test excludes wards and spells targeting others: the
player's Oakflesh does not cover another actor. Summon filtering compares the
living commanded count with the summon limit, not merely “any summon active.”

### Hard gates

Predicates live in [`core/HardGates.h`](../../src/core/HardGates.h), with inputs
from [`context/ContextFacts.h`](../../src/context/ContextFacts.h).

| Reason | Condition |
|---|---|
| `no_follower` | A spell/scroll targets others, with neither a nearby follower nor an ally in the crosshair |
| `no_ally_aimed` | A spell/scroll targets others without held ally aim; restore-health spells also pass for `allyDown` (a teammate a heal can work on, within `fCriticalAllyHealthMaxDistance`, down or missing 65%+ of their health; 0.24.56) |
| `no_workstation` | Craft gear fortifies no craft matching the workstation in the crosshair |
| `skill_not_in_hand` | Skill gear (0.24.64) with none of the skills it fortifies in hand, by the need vector's loadouts (equipped, not drawn; a skill counts for 2 s after it leaves the hands); a piece that is craft gear too passes at its workstation. Also a put-back not due, and a shield while the left hand is busy |
| `not_dark` | A torch is unnecessary under the darkness/light-buff facts |
| `favorite_suppressed` | A favourite spell or weapon under Suppress mode |
| `lock_out_of_reach` | An unlock spell/scroll/staff cannot reach the aimed lock's level, or the lock requires a key |

Ally aim includes teammates and player-side summons/thralls and is held for
four seconds after looking away. `allyDown` includes bleedout and, since
0.24.32, a teammate missing at least 65% health. This heal exception does not
make a buff for others pass without aim, and `no_follower` is checked first.

Unknown unlock reach is not rejected for a numerical lock level, but a
key-only lock rejects it. Reach comes from mapped effect text; it is not an
assumption that every unlock item opens every lock.

Since 0.24.43, of the unlock items of one kind (spells, scrolls, staffs) that
open the lock, only those of the lowest reach survive; the rest drop as
`unlock_overreach` (counted as `filteredByUnlockPick`). Without it, Open
Expert Lock (400 magicka) took the key at a Novice lock beside Open Novice
Lock. A spell does not stand in for a scroll or a staff. An item of unknown
reach is never dropped and does not set the lowest. The unlock spell in hand
counts, though the equipped filter drops it, so an equipped Open Novice Lock
keeps Open Apprentice Lock off the page. A staff without the charge for one
more cast does not count: it neither sets the lowest nor is dropped for it
(0.24.45, `StaffCanCast`; the charge in hand is the hand's charge actor value,
not believed at 0 right after an equip, 0.24.48,
[`core/HandCharge.h`](../../src/core/HandCharge.h)). This is a pick over the survivors,
like `resist_weaker`, not a visitor check
([`core/LockReach.h`](../../src/core/LockReach.h) `OverreachingAmong`).

Both lock filters read the lock in the crosshair, or the last pickable one for
5 seconds after the crosshair leaves it (`LockHold`, 0.24.43): without the
hold, a glance away let every unlock spell back and swapped the key. Another
lock in the crosshair takes over at once. The `lock_in_crosshair` need is not
held; it reads the crosshair, and its weights reach only `utility_unlock` and
`fortify_skill_lockpicking` (0.24.43, [`core/NeedScope.h`](../../src/core/NeedScope.h)),
so a lock in view raises unlock items and nothing else.

**Known defects:** ally facts do not invalidate the inner pipeline gate, and
`no_ally_aimed` falls into `filteredByActiveBuff` rather than
`filteredByHardGate` in the statistics switch. The row's filter reason remains
correct. See [audit A2](12-source-audit.md#a2-high-ally-gates-do-not-invalidate-the-inner-skip-gate)
and [A6](12-source-audit.md#a6-low-ally-aim-drops-are-counted-as-active-buff-drops).

### Resists and refresh

Since 0.24.29 there is **no total-resistance threshold**:

- A resist potion is blocked while a potion's resist to that element runs
  outside its refresh window. Another potion would replace it.
- A resist spell is blocked by its own running resist effects, not by a
  potion or an unrelated spell.
- Hostile/damaging items are not resist-judged; a cloak's resist rider does
  not hide the damage spell. Food is exempt from the item resist check.
- `sResistPotionPick=Greedy` retains the strongest available potion per
  element by cap strength (ties survive). `All` leaves them for scoring.
  Weaker drops are `resist_weaker`.

`fRefreshPriorSec` (default 5 seconds; 0 disables the pass) lets a buff item
through as its blocking effect approaches expiry. Invisibility, muffle,
armour, warming and waterbreathing use the blocking effects' remaining time;
a constant blocker does not expire. At the summon limit, the oldest commanded
summon's timer is the relevant one. Resists use their own potion/spell timers.

### The weapon's coat

Since 0.24.71 a poison is dropped as `weapon_poisoned` while the weapon it
would go on carries another poison with charges left
([`core/WeaponCoat.h`](../../src/core/WeaponCoat.h)). That weapon is the right
hand's, or the left hand's when the right holds none; a staff takes no poison.
The coat's own poison is kept, ready for the reapply when the charges run out;
then every poison is back. A second poison on a coated weapon only replaces
the first. Without it, five poisons took keys in the 30 s after an Oil of
Frost went on (2026-12-16) and all eight keys showed a poison or an oil. The
coat (`ExtraPoison` on the hand's worn stack, which the inventory shows) is
read by the equipment poll (`PlayerActorState::weaponCoat`); a change forces
one pipeline run, as the ammo count does, and logs one
`[StateManager] Weapon coat:` line. It runs with the active-buff filters
(`bFilterActiveBuffs`), is counted with them, and frees a combat-locked key
(`FreesCombatKey`). There is no refresh window: charges, not time, end a coat.
Since 0.24.73 a poison picked from a key or the wheel counts as the coat until
the game shows it on the weapon, for 3 s at most (`WeaponCoat::EffectiveCoat`,
`StateManager::NotePoisonPicked` from the selection tracker): the game took
1.3 s to coat the axe after a wheel pick, and a combat upsert put another
poison on a key in between (2026-12-19 13:17:09). The log line reads
`(picked, going on)` for such a coat. A combat upsert onto a key a filter
freed names that filter (`freed by weapon_poisoned`), where it read "its need
is covered" for every one of them.

`ActorBuffs::refreshDue` tracks the refresh blocks and participates in the
inner skip signature. This does not guarantee that every change to a buff or
resist collection is represented by that signature; see the audit's follow-ups.

### Deduplication and bounds

The key includes source type, unique ID and FormID. Weapon and apparel instance
IDs distinguish stacks when available; UID zero cannot distinguish otherwise
identical keys. This candidate identity is richer than the chosen-row identity
currently passed through selection tracking.

Truncation occurs before ranking and keeps the first 500 survivors by default.
Later sources (especially apparel and torches) can therefore lose eligibility
in a large inventory even if their potential scores are high.

Cooldown durations are initialized from `CandidateConfig`; inspect
`CooldownManager` and that config for source-specific defaults rather than
assuming the legacy eight-source table covers every source.

## 3. Ranking and priors

`PipelineCoordinator::ScoreCandidates` sends filtered candidates to the live
choice ranking when the bootstrap is usable. Every survivor can be ranked on μ,
regardless of sign. There is no live `minimumUtility` or context-weight floor.

`PriorCalculator`, the contextual bandit, multiplicative utility, cold-start
rescue and the old context weights retired with the old engine (D2) in
0.24.57, with its shadow and the no-bootstrap fallback (a missing bootstrap
file reads the copy built into the DLL). The current formula is in
[0-pipeline.md](0-pipeline.md#ranking).

Overrides are evaluated in `AllocateAndLock`, after normal candidate scoring.
They have their own finders and controls; a normal gather switch is not a
promise to disable its corresponding urgent override.

## 4. Configuration

```ini
[Candidates]
sUncastableSpellPolicy = Disallow    ; Disallow / Allow
bEnableSoulGemRecharge = true
sResistPotionPick = Greedy          ; Greedy / All

[Scoring]
fRefreshPriorSec = 5.0
```

These are read through the settings/global configuration path and pushed to the
generator on initialization/reload. Legacy `Penalize` loads as `Allow`; there
is no implemented affordability penalty. `Disallow` removes an unaffordable
spell, while `Allow` retains it.

The old `fMinimumUtility`, `fMinimumContextWeight`, `fColdStartUCBBoost`,
`iTopNCandidates` and `fFavoritesBoostMax` retired with the old engine
(0.24.57). Favourite Suppress is a hard filter; Boost extends the choice
learner's item-bias lifetime through `fFavoriteLifeMult`. The darkness gate's
`fDarkLightLevel` is read from `[Candidates]` since 0.24.57; since 0.24.58 it
also sets the darkness need's curve centre (1 - the level, `core/DarkLevel.h`),
so the gate and the need turn dark at the same light.

## 5. Verification

Use host tests for predicate boundaries and choice math. In game, test each
gate in a quiet scene with unrelated needs and hashes stable; a passing
predicate test does not prove the pipeline reruns. Include looking onto/off
allies, badly hurt allies, resist refresh boundaries, two instances of the
same base item, and apparel reconciliation that changes contents without
changing the entry count.

Related: [state model](1-states.md), [slots](5-slots.md),
[decision log](9-selection-log-v3.md), [source audit](12-source-audit.md).
