# Huginn Slot Architecture

This document describes the multi-page slot system — classification, allocation,
locking, overrides and wildcards — as implemented in **v0.19.x, updated for R7-R11
(v0.24.4) where noted**.

> **Related documentation:**
> - [0-pipeline.md](0-pipeline.md) - Overall pipeline flow including slot allocation
> - [1-states.md](1-states.md) - State models used for override detection
> - [archive/2-classifiers.md](archive/2-classifiers.md) - The old classifiers (archived: their tags retired with D2, 0.24.57; the slot classes read cap(i))
> - [6-ui-ux.md](6-ui-ux.md) - How assignments are rendered (widget, Wheeler)

---

## Overview

- Multi-page slot system (up to 10 pages, up to 10 slots per page)
- 24 slot classifications: effect-based (`DamageAny`, `DamageMagic`, `HealingAny`, …),
  item-type-based (`PotionsAny`, `WeaponsMelee`, per-school spells, …) and
  unrestricted (`Regular`)
- Override system with priority-ordered urgent replacements, routed to slots by
  category filter (`None` / `Any` / `HP` / `MP` / `SP` / `Other`)
- `SlotLocker` for temporal stability (prevents flicker), with a Sticky
  post-activation lock
- Per-page wildcard exploration (`WildcardManager`)
- INI-configurable page/slot layouts via `[Pages]` / `[PageN]` / `[PageN.SlotM]`

Owning code: `src/slot/` (allocation, locking, classification, settings),
`src/override/` (override evaluation), and `src/learning/WildcardManager.{h,cpp}`
(exploration picks — it lives under `learning/` because it draws wildcards by
the choice model's uncertainty, relevance x sd (R10), not by slot layout).

---

## Multi-Page Slot System

```
+-------------------------------------------+
|              Pages (up to 10)             |
|  +------+ +------+ +------+     +------+ |
|  |Page 0| |Page 1| |Page 2| ... |Page 9| |
|  |N slot| |N slot| |N slot|     |N slot| |
|  +------+ +------+ +------+     +------+ |
|      |        |        |            |     |
|      +------cycle  - / = ----------+     |
+-------------------------------------------+
           |
           v
+-------------------------------------------+
|          Display Outputs                  |
|  IntuitionMenu  |  Wheeler  |  ImGui     |
|  (Scaleform HUD)|  (Radial) |  (Debug)   |
+-------------------------------------------+
```

**Key properties:**

- Each page has its own name and its own slot configuration (classification,
  priority, override filter, wildcards, skip-equipped).
- Slot count is per-page (`iSlotCount`, clamped to 1..10).
- Wheeler creates one managed wheel per page.
- Page cycling is bound to `-` and `=` by default (`iPreviousPageKey = 12`,
  `iNextPageKey = 13`, DirectInput scancodes — `src/input/KeybindingSettings.h:24`).
  `hg page <N>` switches directly.
- Switching pages calls `SlotLocker::UnlockAll()` — locks from the previous
  page's context would otherwise hold content the new layout never allocated
  (`src/slot/SlotAllocator.cpp:96`).

**Constants** (`src/slot/SlotSettings.h:17`):
```cpp
inline constexpr size_t MAX_PAGES = 10;
inline constexpr size_t MAX_SLOTS_PER_PAGE = 10;
```

**Code default vs shipped INI.** The compiled-in fallback is **1 page with 8
slots** (`Defaults::PAGE_COUNT`, `Defaults::SLOTS_PER_PAGE`,
`src/slot/SlotSettings.h`), the same layout as page 1 of the shipped
`configs/Huginn.ini`: **8 Regular keys** since 0.22.10. The shipped INI adds a
second page, `Jobs` (the old one-job-per-key default), as a measured fallback,
and keeps `Kit` as a third page, off unless `iPageCount = 3`. Seven layouts --
the old default and six archetypes -- and a set of five test pages live in
`configs/templates/` (see [Shipped INI layout](#shipped-ini-layout-2-pages)).

**Page state and dirty flags** (`src/slot/SlotAllocator.h`):

| Member / method | Purpose |
|---|---|
| `m_currentPage` (`std::atomic<size_t>`) | Active page; written from the input thread, read from the update thread |
| `m_pageChanged` (`std::atomic<bool>`) | Set on page switch; consumed by the update loop to bypass the pipeline hash-skip |
| `PeekPageChanged()` | Non-destructive check, so the flag is not lost if the pipeline guard rejects the tick |
| `MarkPageDirty()` | General "re-run the pipeline" signal — inventory changed, Wheeler closed, a consumer missed a page change |
| `GetConfigSnapshot()` | `shared_ptr` snapshot of all `PageConfig`s, rebuilt only when `SlotSettings::GetGeneration()` changes, so the hot path avoids a shared-lock plus vector copy every tick |

---

## Slot Classification System

`SlotClassification` (`src/core/SlotClassification.h` since R11; it was in
`src/slot/SlotConfig.h`) has 24 values, unchanged: players name them in their
INI layouts (`sClassification = HealingAny`). **What each one matches was
re-derived from cap(i) in R11 (0.24.4)**: `SlotClassifier`
(`src/slot/SlotClassifier.cpp`) asks `core/CapFacets.h`'s `Matches` and
`Classify` (pure, host-tested in `tests/core/CapFacetsTests.cpp`, including
real spells, potions, poisons and food from the three dump fixtures) about the
candidate's subject: its source (the candidate variant), its school and weapon
type (form facts), and the effect catalog's facets of its form. The old spell,
item and scroll classifiers' types and tags are not read for this any more;
they retired with the old engine (D2) in 0.24.57.
Each ranked row carries its subject (`ScoredCandidate::subject`, filled once per
pipeline run); a row built elsewhere is looked up on demand.

### Slot classes, re-derived from cap(i) (R11): the review

The roadmap asked for the classes to be reviewed as a whole when they were
re-derived. Per class, the facets it reads (`core/CapFacets.h` names the
columns), what changed against the classifier version, and why.

| Class | Spells / scrolls (R11) | Items (R11) | Change against the classifiers |
|---|---|---|---|
| **DamageAny** | Damage (the damage or absorb family) | a poison (catalog kind Poison) | Weapons still match, as before. A spell is damage by its effects, not by the classifier's costliest-effect type: a cloak or a rune that deals damage now matches; a Fear does not |
| **DamageMagic** | Damage | -- | as DamageAny, spells and scrolls only |
| **HealingAny** | RestoreHealth (restore_health or restore_health_other) or RegenHealth | not a poison, and RestoreHealth or RegenHealth | food that restores health still matches; a regeneration potion now does |
| **BuffsAny** | not hostile, and Fortify (vital, skill or combat), Regen, Stealth (invisibility, muffle, disguise) or ArmorBuff | not a poison, and Fortify or Invisibility | a Fortify Smithing potion (fortify_skill) now matches (the classifier left utility skills out); food with a fortify rider (LoreRim's "Fortify Magicka" pies) matches |
| **DefensiveAny** | not hostile, and the defense family (armour, ward, spell absorb, reflect, ...) or the resist family | not a poison, and the resist family | Resist Disease counts now; a resist rider on food matches, as the tag did |
| **SummonsAny** | the summon family (creatures, reanimation, bound weapons) | -- | the classifier's `Conjuration` tag arm (any conjuration spell) is gone: a Soul Trap is not a summon |
| **Utility** | not hostile, and vision, utility, movement or cure | not a poison, and cure, utility or vision | slow fall / water walking (movement) and a cure SPELL now count; torches still match |
| **PotionsAny** | -- | catalog kind Potion or Poison | unchanged in intent: not food, not soul gems |
| **PoisonsAny** | -- | kind Poison | unchanged |
| **ScrollsAny** / **SpellsAny** | any scroll / any spell | -- | unchanged |
| **Spells&lt;School&gt;** | the candidate's school (form fact) | -- | unchanged (spells and scrolls) |
| **WeaponsAny** / **WeaponsMelee** / **WeaponsRanged** | -- | -- | from the weapon's type (bow, crossbow, staff = ranged; blades, axes, maces, daggers = melee), the same split the weapon tag encoded |
| **FoodAny** | -- | kind Food, and not Narcotic | R11 (0.24.4) took every food, alcohol included; **0.24.9 takes alcohol out again**, now that cap(i) has a column for it (the user, 2026-10-30: alcohol is a hybrid of food, potion and poison, not food for a food key; 0.24.16 groups drugs with it as narcotics). Rendil's Screaming Cheese and raw fish with a paralysis, which R11's alcohol reading took, are food again |
| **NarcoticsAny** | -- | Narcotic: the `narcotic` column, a potion or food, never a poison | alcohol and drugs, one group (the user, 2026-10-30: "just group into narcotics"; 0.24.9 called it AlcoholAny and the column `alcohol`, 0.24.16 renamed both). Read from the records' drink and drug marks (effects.csv `narcotic`, `core/EffectMapper.h` IsNarcotic: OCF's and LoreRim - Food Tweaks' item keywords, Requiem's and BOOB's effect keywords, and drink or drug MGEFs by plugin and local id: the drink drawback Skyrim.esm 10C645, vanilla's Drugged 0E3CBB and Redwater Skooma effect, Requiem's two Skooma effects, WindhelmSSE's moonshine), no longer guessed from side effects. On LoreRim's 2026-10-10 dump: the 56 drinks and Balmora Blue (food), and the six Skoomas (Sweet Skooma included), Sleeping Tree Sap and the Windhelm Homebrew scene potion, which the load order makes potions: those match PotionsAny too. A poison never matches: the mapper sets the column only on a potion or food, and the class checks the kind as well (a poison is applied, not taken) |
| **AmmoAny** / **ApparelAny** | -- | ammo / apparel candidates | unchanged |
| **Regular** | everything | everything | unchanged |

**No catalog entry** (an out-of-scope form, or before the catalog is ready):
a candidate matches only what its source decides -- Regular, SpellsAny /
ScrollsAny, the school classes, the weapon classes, AmmoAny, ApparelAny,
PotionsAny / FoodAny from its source type -- and no effect class. The choice
score reads only b for such an item too.

**The overlaps, reviewed.** They remain, on purpose: a class is a filter on a
key, not a partition of the items. DamageAny takes weapons and poisons
(an "anything that hurts" key); HealingAny and PotionsAny both take a health
potion; PotionsAny and NarcoticsAny both take a Skooma potion. FoodAny and
NarcoticsAny no longer overlap (0.24.9). A layout that wants disjoint keys
names the narrower class (DamageMagic, PoisonsAny, NarcoticsAny). What matters is
that each class now means its effects, so a player can predict it from what an
item does, and that the slot classes, the filters and the override finders read
the same facets and cannot disagree.

**Classify()** (the class cap's group, the v2 log's and the dump's class) walks
`core/CapFacets.h`'s `kClassPriority`, most specific first: HealingAny,
DamageMagic, PoisonsAny, DamageAny, DefensiveAny, BuffsAny, SummonsAny,
Utility, NarcoticsAny (before PotionsAny, which takes a Skooma potion too), FoodAny,
PotionsAny, ScrollsAny, the weapon classes, AmmoAny, ApparelAny, the school
classes, SpellsAny, then Regular. A weapon classifies as DamageAny, as before
(the class cap groups all weapons there); the class cap still groups all food
(source type Food) as FoodAny, drink included: that grouping is the page's
variety on Regular keys, not a food key, and 0.24.9 and 0.24.16 leave it as it was.

### Regular (Unrestricted)

**Regular** matches every candidate variant. It is also the only classification
that accepts soul gems, which have no dedicated classification — relevant
because the `WeaponCharge` override surfaces a soul gem and therefore needs a
`Regular` slot that also accepts its category (see
[Override placement](#override-placement)).

---

## Slot Configuration Structure

**SlotConfig fields** (`src/slot/SlotConfig.h`):

| Field | Type | Default | Purpose |
|-------|------|---------|---------|
| `classification` | `SlotClassification` | `Regular` | What type of candidate can appear |
| `wildcardsEnabled` | `bool` | `true` | May be the page's wildcard key (the last such key in fill order is; R10) |
| `overrideFilter` | `OverrideFilter` | `Any` | Which override categories accepted (`None`, `Any`, `HP`, `MP`, `SP`, `Other`) |
| `skipEquipped` | `bool` | `true` | Skip candidates already equipped (show alternatives only). Default on since v0.21.51 |
| `remembrance` | `bool` | `true` | Pressing this slot holds what the equip took off here (see [Remembrance](#remembrance)) |
| `priority` | `int8_t` | `0` | Allocation order (higher = filled first) |

---

## Slot Assignment Architecture

The allocator produces `SlotAssignment` objects, not raw content types. There
are three distinct type systems.

### AssignmentType (allocator output)

`src/slot/SlotAssignment.h`:

| Type | Meaning | Notes |
|------|---------|-------|
| **Empty** | Slot has no content | Slot hidden in UI |
| **Normal** | Standard score-based assignment (mu) | Most common |
| **Override** | Forced by an override condition | Stamped with `Core::kPinnedScore`, the +inf sentinel (`SlotAllocator.cpp`) — consumers test `AssignmentType::Override`, never the score |
| **Wildcard** | Exploration pick | Distinct styling in the widget |
| **Remembered** | What pressing this slot took off ([Remembrance](#remembrance)) | Not ranked; labelled "Swap Back". Seating and dedup treat it like an override (`IsPinned()`) |

### SlotVisualState (animation hints)

Computed after locking by `Slot::ComputeVisualStates()` (`src/slot/SlotUtils.h`):

| State | Assigned when | Visual |
|-------|---------------|--------|
| **Override** | `AssignmentType::Override` (checked first) | Slide + flash |
| **Wildcard** | `AssignmentType::Wildcard` | Wildcard treatment |
| **Confirmed** | Slot had content last frame and the same FormID was re-assigned | Single flash |
| **Expiring** | Lock is in its last 40% *and* the raw (pre-lock) assignment for that slot is a different, non-zero FormID | Slow pulse |
| **Normal** | Everything else, including empty slots | Standard rendering |

The `Expiring` threshold is derived from the configured lock duration
(`lockDurationMs * 0.4`), so it scales with the INI setting.

### SlotContentType (display layer)

`SlotContentType` (`src/ui/SlotTypes.h:11`) is a **display-layer concern**, used
by `IntuitionMenu` and the Wheeler backend after converting a `SlotAssignment`
via `SlotUtils::ToSlotContent()`:

| Type | Displayed | Notes |
|------|-----------|-------|
| **Empty** | Nothing | Slot hidden |
| **NoMatch** | "(No damage)" etc. | Shows the slot's classification, dimmed |
| **Spell** | Spell name | Normal recommendation |
| **Wildcard** | Name | Exploration pick |
| **Potion** | Potion name | Generic fallback |
| **HealthPotion** / **MagickaPotion** / **StaminaPotion** | Potion name | Per-vital styling |
| **MeleeWeapon** / **RangedWeapon** | Weapon name | |
| **Ammo** | Arrow/bolt name | Equipped as ammo, not as a weapon |
| **SoulGem** | Soul gem name | Informational — the weapon needs recharging |

---

## Override System

Urgent conditions bypass normal scoring and are force-placed into slots.
`OverrideManager::EvaluateOverrides()` reports which conditions are urgent as an
`OverrideCollection`; it never touches the scored candidate list. The pipeline
hands that collection to `SlotAllocator` (placement), `SlotLocker` (lock
breaking) and the display path (auto-focus, subtexts).

### Override Rules

Priorities are fixed constants (`src/override/OverrideConditions.h:20`).
Thresholds are runtime settings; the table gives the default (the code default
and the shipped INI value are the same).

| Priority | Condition | Category | Activation threshold | Hysteresis gap | Item surfaced | INI toggle |
|---|---|---|---|---|---|---|
| 100 | **CriticalHealth** | HP | HP < 35% | +15% | Best health potion | `bEnableCriticalHealth` |
| 70 | **CriticalMagicka** | MP | MP < 35% | +15% | Best magicka potion | `bEnableCriticalMagicka` |
| 60 | **CriticalStamina** | SP | SP < 35% | +15% | Best stamina potion | `bEnableCriticalStamina` |
| 50 | **Drowning** | Other | Underwater with no waterbreathing buff (boolean, not threshold-based) | n/a | Waterbreathing **potion** | `bEnableDrowning` |
| 40 | **LowAmmo** | Other | Bow/crossbow equipped and ammo < 10 (absolute count) | +15 | Best arrow/bolt in inventory | `bEnableLowAmmo` |
| 35 | **WeaponCharge** | Other | Enchanted weapon equipped and charge < 25% | +5% | Best **filled** soul gem | `bEnableWeaponCharge` |

`WeaponCharge`'s threshold is deliberately non-zero: activation is
`charge < threshold`, and a drained enchanted weapon keeps a small unusable
charge remainder rather than exactly 0, so a 0.0 threshold would never fire.

Drowning surfaces an item (a potion, or food that carries waterbreathing; never
a poison): the longest-lasting one with the catalog's Waterbreathing facet
(R11). Waterbreathing *spells* reach the player through the score (the
`underwater` and `deep_water_ahead` needs).

**R11: the finders read the effect catalog.** Which items each override may
surface is decided by `core/CapFacets.h` facets of the item's form, not by the
old classifiers' types and tags: a restore potion is catalog kind Potion with
the RestoreHealth / RestoreMagicka / RestoreStamina facet, ranked by what
its restore row of that vital gives back within the urgent window (an effect
walk, `PotionRestoreWithin`; not `ItemData::magnitude`, which is the costliest
effect's, so a "Restore Health 120 + Restore Magicka 30" potion counts 30 as a
magicka potion); the restore-spell fallback takes the spells with that facet
(its own effect walk measures the amount); the Poisoned cure is CurePoison and
not a poison; waterbreathing ranks on its own row's duration. Pure before
impure is the catalog's self_harm, intoxication and hostile facets
(`Core::Facets::HasSideEffect`), not `ItemData`'s damage / ravage / weakness
tags. An item the catalog has no entry for is not offered by an override.

**Override category** (`src/override/OverrideConditions.h:38`):
```cpp
enum class OverrideCategory : uint8_t {
    HP,      // CriticalHealth
    MP,      // CriticalMagicka
    SP,      // CriticalStamina
    Other    // Drowning, LowAmmo, WeaponCharge
};
```

A parallel `OverrideCondition` enum stamps each result with the evaluator that
produced it. It exists as a dedup/latch key: unlike `reason`, it never embeds
live values (an ammo count inside a reason string would defeat any dedup keyed
on it). An unstamped result (`Unknown`) is treated as always-log, so a missing
stamp is loud rather than silently aliasing another condition's latch entry.

**Potion selection.** All three vitals finders share one policy
(`SelectPotion`): prefer the best *pure* potion from
`BestRestorePotion` (R11: the potions with the restore facet, ranked by what
they restore within the urgent window, `ItemData::RestoredWithin`; it replaced
`ItemRegistry`'s pick by classifier type), and fall back to one with harmful side effects
(skooma and friends) only when `bAllowImpurePotions = true` (default true). If
neither exists the condition still reports as active but carries no candidate,
and the allocator skips it.

**Hysteresis is a release gap, not an absolute value.** Once active, a
threshold-based override deactivates only when the value reaches
`activationThreshold + hysteresisGap` **and** the minimum duration
(`fMinOverrideDurationMs`, default 2000 ms) has elapsed
(`CheckThresholdHysteresis`, `src/override/OverrideManager.cpp:552`). With the
shipped health values that reads: activate below 35%, release at or above 50%.

```
Time ->
Health %:  38% -> 30% -> 40% -> 33% -> 55%
            |      |      |      |      |
            |   ACTIVATE  |      |   DEACTIVATE
            |  (below 35%)|      |  (at/above 50%)
            |      |--hold-hold--hold---|
```

Boolean conditions (Drowning) use `CheckHysteresis` instead: they stay active
until the condition clears *and* the minimum duration has elapsed.

`OverrideManager::Update(deltaMs)` returns `true` when an active latch crossed
its minimum-duration window this tick. Deactivation is only decided inside a
pipeline run, so the caller must force one (`MarkPageDirty`) or a lapsed
override lingers on screen while the pipeline is idle.

### Override Filter

Slots restrict which override categories they accept
(`AcceptsOverride`, `src/slot/SlotAllocator.cpp:32`):

| Filter | Accepts | INI spellings accepted |
|--------|---------|---|
| **None** | Nothing | `false`, `none`, `off` |
| **Any** | HP, MP, SP and Other | `true`, `any`, `all` |
| **HP** | CriticalHealth only | `hp`, `health` |
| **MP** | CriticalMagicka only | `mp`, `magicka`, `mana` |
| **SP** | CriticalStamina only | `sp`, `stamina` |
| **Other** | Drowning, LowAmmo, WeaponCharge only | `other`, `misc` |

`Other` is why the shipped Page 0 reserves Slot 6 (key 7): an `Other`-only slot rejects
HP/MP/SP, so the vitals overrides — which outrank all three `Other` conditions —
cannot starve the soul-gem / ammo / drowning prompts when several fire at once.
Parsing is case-insensitive; an unrecognised value falls back to `Any` with a
warning.

### Override placement

Placement happens in two passes inside allocation (below). Two config-level
checks back it up, both run from `SlotAllocator::Initialize()` at startup and on
every settings reload (`ValidateOverridePlaceability`,
`src/slot/SlotAllocator.cpp:643`):

1. **Unplaceable check.** For every *enabled* condition, verify that some slot
   on some page accepts its category. Failures are logged as a warning *and*
   surfaced in-game via `RE::DebugNotification` naming the conditions.
2. **Contention heuristic.** Warn (log only) when more enabled conditions map to
   a category than the best *single* page has accepting slots. The binding
   constraint is per-page, because the same higher-priority conditions win on
   every page. The heuristic is deliberately one-sided: a warning means real
   risk, but silence does not prove safety — `Any` slots are credited to every
   category here yet hold only one override at runtime.

At runtime the backstop is the `displaced` log: when a page accepts the category
but every accepting slot is already taken by a higher-priority override, that
transition logs once at `info`.

---

## Slot Allocation Pipeline

`SlotAllocator::AllocateSlotsInternal()` (`src/slot/SlotAllocator.cpp`) is a
five-pass fill over a priority-ordered slot list. Passes 1-2 decide WHICH items
are shown, by rank; passes 3-5 decide WHERE they sit.

1. **Overrides** take a slot whose filter and classification accept them.
   Then **Remembrance** holds (Pass 1a) take the slot the player pressed, and
   the slot hold (Pass 1c) keeps seated items against near-tied challengers.
   A seated item gives way when its best challenger clears the challenger
   rule's line (`fChallengerConfidence`, `fChallengerMinGap`; the fixed
   `fChallengerMargin` without beliefs). `bTestAllChallengers = 1` (0.24.13)
   asks the rest in rank order when the best one misses the RULE's line, and
   the first that clears it takes the key: a surely-better item gets in while
   an uncertain top rival would have kept the holder, at the cost of a little
   more movement. Under the fixed margin the switch changes nothing (a lower
   score cannot clear a line the best one missed, so the hold stops there),
   which keeps the golden snapshots and the fallback ranking bit-identical
   (`tests/core/ChallengerRuleTests.cpp`). No swap-back holds either way:
   every swap clears a line >= 0 that is symmetric in its pair. `[Hold]`
   lines end `; K higher challenger(s) missed the line` for such a give-way.
2. **Rank fill** gives every remaining slot the best candidate it accepts.
3. **Seating** puts items that were already on screen back in the slots they
   held (see [Seating](#seating-anti-juggling) below).
4. **Refill** gives the next best candidate to any slot seating vacated.
5. **Record** stores the arrangement for the next allocation of this page.

Passes 3-5 run only while `bKeepSlotPositions` is on (the default). They are the
one part of allocation that is NOT stateless: the seating memory is a per-page
array of dedup keys on the allocator, guarded by `m_seatingMutex`. Everything
else about a call is still a pure function of its inputs.

```
   scored candidates            active overrides
   (sorted by score)         (sorted by priority)
           |                          |
           v                          v
  +-------------------------------------------------+
  | priority order = slots sorted by config.priority |
  +-------------------------------------------------+
           |
           v
  PASS 1   override -> highest-priority slot that accepts its
           CATEGORY *and* matches its CLASSIFICATION
           |
           v
  PASS 1b  leftover override -> highest-priority empty slot that
           accepts its category (classification ignored)
           |
           v
  PASS 1a  remembered item -> the slot the player pressed
           (classification ignored; skipped if an override has it,
           or the page already shows its name)
           |
           v
  PASS 1c  hold seated items unless a challenger clears the line
           (the challenger rule; the fixed margin without beliefs;
           the best challenger, or all in rank order: bTestAllChallengers)
           |
           v
  PASS 2   remaining slots <- best matching candidate, deduped
           by FormID and by name (Regular keys: after the class cap)
           |
           v
     SlotLocker::ApplyLocks -> ComputeVisualStates -> widget / Wheeler
```

### Priority order

`ComputePriorityOrder()` (`src/slot/SlotAllocator.cpp:545`) writes slot indices
into a fixed `std::array<size_t, MAX_SLOTS_PER_PAGE>` — no heap allocation —
sorted by `config.priority` descending. A page configured with more slots than
`MAX_SLOTS_PER_PAGE` logs a warning rather than silently dropping the overflow.

### Pass 1 — type-matched override placement

For each active override (already priority-sorted), walk slots in priority order
and take the first that (a) accepts the override's category, (b) is still empty,
and (c) whose classification the override's candidate actually matches. Both the
FormID and the name are recorded as assigned.

**Pinned or marked in place.** Before that walk, an override whose item is
already on the page may simply *mark* the slot showing it (label and pulse, no
second copy), so nothing moves. The quieter prompts -- low ammo, soul gem,
drowning -- always do. The three vitals do not by default: health, magicka and
stamina are **pinned** to their configured slot, so the emergency key is muscle
memory (`[Overrides] bPin{Health,Magicka,Stamina}ToSlot`, all on). Set one to
0 and that vital marks in place too. Either way, a stale lock on the override's
item in another slot is released in the same pass (`SlotLocker::ApplyLocks`), so
the item never bounces between two slots.

### Pass 1b — override fallback

Any override not placed in Pass 1 gets a second walk that drops the
classification requirement: the first empty slot accepting the category wins. If
even that fails, one of three things happens:

- accepting slots existed but were occupied → `displaced`, logged once per
  transition at `info`;
- no slot on **any** page accepts the category → a genuine config gap, warned
  once per condition (latched on the condition enum, not the reason string);
- another page accepts it → silence, because the override is reachable by
  paging to that page or opening its wheel.

### Pass 2 — normal fill

For every still-empty slot in priority order, `FindBestCandidate()`
(`src/slot/SlotAllocator.cpp:575`) scans the score-sorted candidate list and
returns the first candidate that:

1. is not already assigned **by FormID**, and
2. is not already assigned **by name** — this catches duplicate enchanted items
   that share a name across different FormIDs, and
3. matches the slot's classification, and
4. is not equipped, when `skipEquipped` is set. Equipped-ness is checked twice:
   the candidate's own `isEquipped` flag (from the weapon registry scan) *and*
   `PlayerActorState::IsItemEquipped` (the ~100 ms equipment poll), to cover the
   timing gap between the two.

R10: the fill places ranked rows only. The wildcard is not a candidate flag
any more but a placement on the page's wildcard key (see
[Wildcard System](#wildcard-system)), so the fill's old wildcard re-run is gone.

Duplicates are simply filtered out. There is no learner penalty for being a
duplicate.

### The slot class cap (Regular keys)

One strong slot class could take the whole page: a hungry character at an
alchemy lab got eight foods on eight keys and none of the craft gear
(2026-10-05). On a **Regular** key, the first `iClassFreeSlots` items of one
class on the page (3) compete at full score; each one past that competes at
+ ln `fClassRepeatDiscount` (x0.5 on exp(score)), then + 2 ln d (x0.25), and so on
(additive on the score since R7, `SlotClassCap.h`). Keys with a job are never
capped, and overrides and Remembrance holds are never moved for it, though they
count towards their class.

Called the "need cap" before 0.23.8 (keys `iNeedFreeSlots`,
`fNeedRepeatDiscount`, class `NeedCap`); renamed because "need" now means the
need vector of the engine rewrite. The selection log's JSONL keeps its `need`
column for `tools/replay`.

- **A class** is `SlotClassifier::Classify`, except that all food and drink is
  one class: foods classify by their effect (HealingAny, DefensiveAny, BuffsAny,
  FoodAny), so seven foods on a page never had more than three in one class.
- **Placement only.** `FindBestCandidate` weighs a Regular key's choice by the
  cap (`src/slot/SlotClassCap.h`); ranking, the learner and the selection log keep
  every item's true score, so learning never sees an item as worse because a
  sibling took a key first.
- **The hold uses it too** (Pass 1c), or a crowd that formed before the cap
  applied would stay. Every held item is counted before any is judged, and a
  held item's term is its rank by score within its class -- the weakest of
  four held weapons holds at + ln d (x0.5 on exp(score)), the other three at full. The item being
  judged leaves the count while its challenger is found, so a challenger of
  the same class is weighed as the holder was. Counted slot by slot instead,
  a challenger for a high-priority slot could not see the holders further
  down: four weapons got through on an all-Regular page (vanilla, 2026-10-06
  17:13:24), and a weapon was swapped for a weapon (17:14:11).
- **Why from the 4th item, not the 2nd.** Replayed on 653 picks
  (`tools/replay/replay.py`): the cap at 3 free and x0.5 kept the chosen item
  in the top 8 at 76.3% (76.7% without) and menu picks at 30.8% (29.7%), and no
  page held five of one class (196 did without). Discounting from the 2nd item
  cost 3-10 points overall and up to 25 on potions.
- **The combat upsert uses it too** (0.24.68, `Core::UpsertClassCap`): a
  combat-locked key holds against the page fill, so the cap reached a fight
  only through the upsert, which compared raw scores until 0.24.68. See
  [Combat upsert](#combat-upsert-class-cap) below.
- `[SlotClassCap]` (debug) logs, on change, which items the cap kept off a page.
  `fClassRepeatDiscount = 1.0` turns it off.

### The effect repeat discount (Regular keys, 0.24.61)

The class cap's classes are coarse (DamageMagic, HealingAny, ...) and allow
three free, so a page of three frost spells passes it. On the mage's logs
(2026-10-31..12-06, 14,427 contexts) the top 8 by ranking held three or more
items of one kind and effect in 53% of contexts and the shown page in 22%,
mostly three to five frost or fire spells, while the top of the ranking is
nearly tied (rank 8 to 9: median 0.065 in mu, sd about 1.6). Near-duplicates
take share mostly from each other (nested logit), so the user's rule
(2026-12-06) is **the best of each effect before seconds**: on a Regular key,
an item with `iEffectFreeSlots` (1) items of its cluster standing ahead of it
in the cluster's order competes at + ln `fEffectRepeatDiscount` (x0.5 on
exp(score)), then + 2 ln d, and so on (`core/EffectRepeat.h`,
`core/SlotAllocCore.h` `Engine::DecideEffectTerms`).
`bEffectRepeatDiscount = 0` or `fEffectRepeatDiscount = 1.0` turns it off
(0.01 is the least it takes: at 0 the term is -inf, and -inf - -inf is NaN);
all three are `[SlotLocker]` keys, read by every allocation (`hg reload`, dMenu).

- **The cluster** (`EffectRepeat::KeyOf`, from cap(i), the catalog kind and
  the primary effect): gear by its type (a weapon's first `weapon_type_*`,
  ammo's `ammo_arrow` / `ammo_bolt`, armour's first `armour_slot_*`: a fire
  sword and a frost sword are two swords); everything else (a staff too) by
  its **primary effect**, the column of its costliest kept effect row -- the
  game's own per-effect cost, the effect `GetCostliestEffectItem` picks and
  that sets a spell's school and icon (`Effect::CostliestColumn`, carried on
  the catalog entry) -- resolved to a column cap(i) holds (a family, or a
  heal cast at someone else that cap(i) carries as `restore_health_other`, is
  the largest specific of that family). Not cap(i)'s largest value: cap(i) is
  a percentile within each column's own population or a presence 1, so a weak
  rider in a small population outranked the damage (the first draft keyed
  Eruption by its stagger, with the shock spells; the review, 2026-12-06). An
  item with no costed row falls back to cap(i)'s largest specific (the
  `self_harm` family skipped); with no effect, the kind alone (soul gems,
  torches). The kind is part of the key -- a spell, a scroll, a staff, a
  potion, a poison and a food are apart -- and so is TargetsOthers (Fire Shell
  on Target is not a repeat of Fire Shell on Self, as the combat upsert's
  one-answer rule reads it). Computed once per form lookup
  (`Effect::FacetsOfForm`, from the facets it already has).
  On the 2026-12-06 dump, against the draft's key: 71 of 1,066 spells and 34
  of 315 potions changed cluster; of the 143 spells carrying frost, fire or
  shock damage, 5 are not keyed by it (the draft: 7) -- the three Encase In
  Nightmare (soul trap costs more than the shock), Meridia's Light (its light)
  and Unbounded Freezing (no costed row: the fallback reads its paralysis).
- **Exempt** (cluster 0: never discounted, never counted): summons (the summon
  family, bound weapons included) -- pinned for later by the user, a TODO in
  `core/EffectRepeat.h` -- and an item the catalog has no entry for.
- **The leader map** (the second review, 2026-12-06). Which item of a
  cluster is first is the page's memory, not what the page shows and not the
  scores alone: `PageMemory::effectOrder` (the snapshot's EORD line) keeps
  the order each cluster's rows stand in, from run to run, whether a row is on
  the page or not. Each run, before anything is placed, per cluster: the rows
  it remembers keep their order; rows new to it join at the back -- first the
  ones a key of the page holds as its seat (key priority order), then the
  rest best first; then the tiers, top down, each against the best row below
  it, never a neighbour. The leaders (the first `iEffectFreeSlots`) keep the
  lead while no row below beats the weakest of them by the lead's margin,
  ln(1 + `fChallengerMargin`) with the margin clamped to [0.25, 1] (0.405 at
  the default; `EffectRepeat::LeadMargin`); the best row below that does takes
  its place and the weakest steps down to the head of the rest, and again;
  then each place below, one row a tier, the same way. So the leader trails
  the cluster's best by at most the margin however many twins stand near it
  (the third review: frost A 3.00, B 3.35, C 3.70 learned in that order kept
  C, the best, last and most discounted when a row could pass only its
  neighbour; now C, A, B). Not the challenger rule's
  per-pair line: two twins share most of their features, so their
  sigma_Delta is small and the rule's line between them sits near
  `fChallengerMinGap` (0 by default), and a lead that changes hands re-rates
  two rows -- up to two keys, where a swap the hold lets through is one. A row
  is counted when it is a **ranked row** (a candidate, not remembered-only,
  one per dedup key): on the page or not, equipped or not (the frost spell in
  the hand is the frost spell the player has), shown by an override or as the
  wildcard or not. One that is not a ranked row for a while (used up,
  filtered) keeps its place, uncounted, for `fHomeKeyMemorySec` (at least
  10 s, `EffectRepeat::kMinAbsenceSec`: at 0 a brief filter would hand the
  lead to the twin for good), then drops out and comes back new. The leader -- the first `iEffectFreeSlots` -- is at
  full score, each one behind at its place's term. So the leader keeps its
  full score through an override pinned on its key (`bPin*ToSlot`), a cast
  that equips it, the wildcard's seat: read off the page, an HP override on
  the best frost spell's key made its twin the first of the cluster for good,
  and the best one came back discounted and lost its key to a fire spell (D
  5.0, F2 4.7, X 4.38: X, F2, Y; now D, X, Y). A twin whose score wobbles
  past the leader within the margin re-rates nobody (read off a rank by
  score, F1 5.00 and F2 4.95 with X 4.25 moved F1's key to X and back).
  The map starts over on a game load (`SlotAllocator::Reset`), a page switch
  (`SetCurrentPage`, every page's) and a settings reload (the layout
  generation every `LoadFromIni` bumps: the memory is not read), and is empty
  with the discount off. After a page switch the seats remain, and the rows
  they hold join first, so a leader within the margin of its twin keeps the
  lead and its key (rebuilt by score, D 5.0 lost its key to twin F2 5.3 on
  the way back).
- **Decided once per run.** Every row's term is fixed before the overrides,
  the hold, the fill, the seating, the rehome and the draw run, and nothing
  placed or given way during the run re-rates another row: read off the
  page as the hold went, a holder was weighed as second while its twin still
  held, gave its key away, and the twin gave way later in the same pass (key A
  t1 -> X -> Y, key B t2 -> Y -> t2 over two runs, where the plain hold makes
  one change). So within a run the allocation is the plain one on the scores
  raw + term, and the property test in `ChallengerRuleTests.cpp` checks exactly
  that, page for page and seat for seat, on 24,000 passes with scores moving
  and items leaving and coming back, equipped, shown by pinned overrides and
  as the cached wildcard; and that every row's place is the one a plain
  reference of the rule gives it from the raw scores and its own history
  (window, seats, tiers), every pass, nothing skipped.
  Between runs a term moves only when its cluster's ranked rows change or a
  lead changes hands. (The class cap still counts its holders up front in the
  hold, `holderCap`, and so still counts a holder that gives way later in the
  same pass; left as it was.)
- **Through the hold, as the class cap.** **A held second frost spell** holds
  at its discounted score, mu + ln 0.5; it gives way only to a challenger that
  clears the challenger rule's line (`fChallengerConfidence`,
  `fChallengerMinGap`; the fixed margin without beliefs) against that
  discounted score. With the line at about 0.4-1.7 in mu, a near-tied
  challenger does not move it: the page changes where a clearly better other
  effect waits, and on keys freed for any other reason (the fill applies the
  full discount). A twin arriving within the margin of the leader stands
  behind it; one clearing it takes the lead.
- **The wildcard** on its seat and **overrides** are not discounted; **a key
  with a job** is not either. The seat's displaced row moves over the weakest
  row **as the page weighs it** (`RehomeFor`: a discounted twin is weaker than
  a unique effect a little above its raw score), and **the wildcard draw**
  weighs each row after its term, the cut on the same scale (the leaving row's
  term, or with the seat empty the lowest ranked row's): the twins the
  discount just kept off are the best-scored rows not shown, and on raw scores
  they led the draw and raised the chance of a roll, putting the second frost
  spell back through the exploration key. A twin well ahead of the cut is
  still drawn.
- **Placement only**, like the class cap: ranking, the learner and the
  selection log keep every item's true score. The memoryless page the combat
  upsert reads (`core/SlotAllocStateless.h`) applies it too, on the live run's
  cluster order (`MakeStateless` keeps `effectOrder`, the caller sets it), so
  an upsert asks for the page the live run de-duplicates: gear has no
  one-answer rule, and ranked by score alone it asked for a second sword the
  live page kept behind its leader.
- **Measured** (offline replay of the stateless page: eight Regular keys with
  the class cap, on the mage's 14,427 contexts and 1,532 key / wheel picks;
  the cluster by the primary effect, from the 2026-12-06 dump, for 76% of the
  rows' forms, cap(i)'s largest specific for the rest; each row's term from
  its place among the eligible rows of its cluster by score, as a page with
  no memory decides it): x0.5 with one free cut pages with 3+ of one kind and
  effect from 29.3% to 2.3% and 2+ from 88% to 47%, and took 57 picked items
  off the page while putting 25 on (net -2.1 points); menu reach-ins on the
  page 18 of 175 against 19. x0.25 reached 0.1% / 19% at -5.9 points, x0.75
  11.2% / 72% at -1.0. Two free at x0.5: 7.8% / 87% at -0.7 points. Picks
  lean toward what was shown, so the cost is an upper bound; the live page
  also moves less than the stateless one (the hold, the leader map).
- `[EffectRepeat]` (debug) logs, on change, which items the discount kept off
  a page (the row the class cap alone would have placed) and their cluster;
  `[Hold]` lines print the class cap and effect terms apart and whether the
  effect decided a give-way; the heartbeat counts the changes it decided as
  churn cause `effect` (hold churn in `tools/soak/churn_per_press.py`).

---

## Slot Priority System

Slot priority is a **user-defined `int8_t`** (range -128..127; the shipped pages
use 0..9). Higher-priority slots are filled first and therefore get first pick
of the candidate pool. Ties keep slot-index order (`ComputePriorityOrder` uses
`std::stable_sort`, #147); the shipped pages use distinct priorities anyway.

**Slot priority is a different system from override priority.** Override
priority is a fixed constant per condition (`CRITICAL_HEALTH = 100`, …) and
governs collection ordering, lock breaking and Wheeler auto-focus gating. Slot
priority governs fill order only. Neither reads the other.

### Code default layout (1 page, 8 slots)

`Defaults::PAGE0_SLOTS`, `src/slot/SlotSettings.h` -- eight Regular keys, the
same as the shipped INI since 0.22.10:

| Key | Classification | Priority | Overrides |
|-----|----------------|----------|-----------|
| 1 | Regular | 7 | HP |
| 2 | Regular | 6 | MP |
| 3 | Regular | 5 | SP |
| 4 | Regular | 4 | None |
| 5 | Regular | 3 | None |
| 6 | Regular | 2 | None |
| 7 | Regular | 1 | **Other** |
| 8 | Regular | 0 | None |

Every slot has wildcards on (the health key turns them off itself),
skip-equipped on and swap back on. Key 7's `Other` filter reserves a home for
the soul-gem / low-ammo / drowning prompts.

**Why Regular.** One page of plain slots is the end state Huginn is measured
against (roadmap, "What Huginn is measured by"): labels and classes exist
because the recommender is not there yet, and goal 2 counts presses on labeled
slots, so a labeled default would set that number rather than the recommender.
The previous default gave every key a job (1 weapon, 2 attack magic, 3 heal,
4 defend, 5 buff, 6 potion, 7 situational, 8 wildcard) and is kept as
`configs/templates/job-per-key.ini`. Slots on pages 1+ default to `Regular`, wildcards on, override filter
`None`, skip-equipped on, priority `slotCount - index - 1`.

### Shipped INI layout (2 pages)

Most players never edit the INI, so these pages are the product.

| In game | Name | Layout |
|---------|------|--------|
| 1 | Huginn | The code default above: eight Regular keys |
| 2 | Jobs | The previous default: Weapon, Attack magic, Heal, Defend, Buff, Potion, Regular, Regular; emergencies on the same keys as page 1 |
| (3) | Kit | Off by default (`iPageCount = 3` turns it on): Potions, Food, Scrolls, Utility, Summons, Ammo, craft gear, Regular; no overrides |

**Why Jobs is shipped.** It is the fallback, and it is measured. Every press on
it counts as `labeled=` (keys 1-6) and `offPage=`, and every trip to it as
`pageFlips=`, in the `[Soak]` heartbeat's goal-2 fields. If those stay rare the
slot filters can go; if not, they show where the plain page falls short.

**Test pages** (`configs/templates/test-pages.ini`), added after the pages above
for testing and log reading:

| In game | Name | Layout |
|---------|------|--------|
| 3 | T: Emergencies | Regular keys with HP / MP / SP / Other on 1-4; key 5 PotionsAny with no overrides as a control |
| 4 | T: Classes A | Ten keys, one class each: WeaponsMelee, WeaponsRanged, AmmoAny, DamageMagic, HealingAny, DefensiveAny, SummonsAny, BuffsAny, Utility, ScrollsAny |
| 5 | T: Classes B | PotionsAny, FoodAny, NarcoticsAny, ApparelAny, DamageAny and the five spell schools |
| 6 | T: Ranking | Eight Regular keys with no overrides, wildcards or swap back: churn from ranking and the hold alone |
| 7 | T: Swap | Swap back and equip: one key with `bSkipEquipped = 0`, one with `bRemembrance = 0` |

The test pages run with wildcards and swap back off unless that is what they
test.

**Templates** (`configs/templates/`): job-per-key (the default before 0.22.10:
a job per key plus the Kit page), battlemage, paladin, pure-mage,
stealth-archer, summoner, survivalist. Each is a page layout to paste over
`[Pages]` and the page sections. All keep the flagship's emergency keys (health
1, magicka 2, stamina 3) and a key-7 home for the `Other` prompts, so switching
template never moves "heal me".

---

## Seating (anti-juggling)

Ranking decides which items are shown. Seating decides where they sit, and its
whole job is that the answer stops changing.

Without it, one item arriving or leaving shifted every item below it by a slot.
The recommendations stayed correct and every key under the player's fingers
changed meaning — dropping an Iron Mace moved Flames from key 3 to key 4, and
picking the mace back up moved it back (2026-09-19 log, 22:57:26 and 22:57:56).

**The memory.** One dedup key (`formID + uniqueID + sourceType`, the same key
the registries and `GetDeduplicationKey()` use) per slot, per page, on the
allocator. The allocator has to own it: `SlotLocker` is keyed by slot index and
knows only the display page, and the Wheeler pages never reach the locker at
all, so nothing else sees every page.

**One owner per key (0.24.6).** Seats, last placements, home claims and
departures name an item by its key, so a key must name one row of the list.
The game's list has one: `CandidateFilters` drops a second candidate of a key
as `duplicate` (two plain stacks of one weapon form with no `ExtraUniqueID`,
say), and a Remembrance row is added only for a form no ranked row has, once.
What does reach the allocation is several rows of one *form* with different
keys (a tempered or enchanted stack with its own uniqueID beside the plain
one: one form, one key on the page, by the formID dedup), several forms of one
*name* (two enchanted copies, a player-made item: one name per page, below),
and a spell and a scroll of one effect (different forms and source types:
different keys, ordinary rows). The core does not rely on the filter: the key's
row is the first ranked row with it in list order (the scorer's order, so its
best), else the first remembered-only row; any other row with the key is
*shadowed* and no pass places it, finds it or draws it
(`Engine::MarkShadowed`, `OwnerOf`). Before this every "the row with this key"
lookup (the hold's owners and guests, the wildcard seat's owner) took the
first match while the fill could place another, so a key the page showed could
read as free; on synthetic pages with shared keys that left pages that never
settled (a `HoldGaveWay` every pass with no visible change) under the
challenger rule and the fixed margin alike (R9's verifier). Host-tested: the R9
property test's worlds with duplicate keys and names kept settle on both paths
(`tests/core/ChallengerRuleTests.cpp`).

**One name per page (0.24.6).** Every pass that puts an item on a key checks
the form and the display name against what the page already shows: the fill
and the draw did, and since 0.24.6 the override passes, the Remembrance pass
and the slot hold's owners and guests do too. Two forms of one name read as one item to
the player, and `SlotLocker`'s post-lock dedup clears one of them by name
anyway (`core/DedupRules.h`). The hold was the gap: it checked its seat owners
only against what the overrides and holds had placed, so two seated forms
named alike (R10's synthetic seeds 409 and 459, two Normal "Twin" rows) were
both held. Now the owner the fill would serve first keeps its seat and the
other is an ordinary row, which the name dedup keeps off the page. A guest (an
item standing on another key because an override sits in its seat) was the
second gap: it was checked against the overrides and holds only, not against
the seat owners the hold had already kept, so a page could read [Twin]
[override] [Twin], or show one form on two keys when the guest was a second
stack of a held owner. A guest is now checked against what the page will show:
the overrides, the holds and every holder accepted before it; one that shares
a form or a name with them waits off the page. The golden test's page
invariant checks every row: at most one wildcard, only on its key, no form
twice, no name twice, no shadowed row; besides the generator's sequences, it
runs on 2000 worlds built to reach the guest case (an override pinned in a
seat whose owner stands as a guest, a third seat's owner its twin).

**Pass 3 resolves chains, not swaps.** A departure shifts a run of items up by
one, so putting them back starts at the bottom: the last item drops into the
hole the departure left, which frees the seat the item above it wants, and so on
up the run. The pass is therefore rounds of "move into an empty seat you own"
until nothing moves, followed by one pass for genuine two-item cycles — which a
chain cannot produce, and which no number of rounds can resolve because neither
seat is ever empty.

**What seating will not do:**

- **Move an override, or move into one.** The override pass chose that slot for
  that item and the subtext says so.
- **Seat an item where the layout forbids it.** A returner must pass the same
  classification, wildcard and skip-equipped tests `FindBestCandidate` applies
  when picking one in the first place.
- **Survive a layout reload.** A slot whose classification changed is not the
  slot the memory is about, so a generation bump clears every seat.
- **Let an override rehome its neighbour.** An override slot keeps the seat of
  whatever normally lives there, and the item it displaced keeps its claim
  rather than taking a seat where it was pushed. Otherwise a single low-health
  potion would permanently move the displaced item's key, which is the failure
  this feature exists to prevent.

**Home keys: a seat survives a short absence.** A seat is freed the moment
its owner leaves the screen, so an item that dropped off for a few seconds --
outranked through a burst of refreshes -- came back to whatever key was open.
Across 21 logs (2026-09-30 to 10-06), 1,073 of 1,365 returns within ten
minutes landed on a different key, nearly all of them within a minute. So:

- **The memory.** `m_departed`: per page and slot, the last 3 seat owners that
  left the screen entirely, and when. Written by `RecordSeating`, cleared with
  the seats (game load, layout reload). In memory only.
- **The rule** (phase 0 of `ApplySeating`). A *returner* is on screen, has no
  seat, and left a slot of this page within `fHomeKeyMemorySec` (60 s). It
  takes that slot's seat back from whatever filled the gap -- anything that
  arrived after it left only filled the gap -- and phases 1-2 move it: into
  the slot if empty, else by the swap, which puts the gap-filler where the
  returner landed. The transfer is written to `m_seating` at once; left to
  `RecordSeating`, the gap-filler, still on screen, would keep the seat.
- **Only where the move can happen.** The home slot must take the returner,
  and its occupant must fit the returner's slot. Otherwise the returner keeps
  the key it landed on, which becomes its seat: a recommendation is never
  hidden to wait for a key. Two returners for one slot: the one that left last
  wins.
- **The right of first refusal.** Blocked only by an override or a Remembrance
  hold, the returner claims the seat anyway and waits, shown where it landed --
  as an item an override displaced already does. It is held there (a guest in
  the slot hold) until the hold ends, not moved by the fill when another slot
  empties. When the slot frees, the slot
  hold seats it there unless a challenger clears the challenger rule's line
  (`fChallengerConfidence`, `fChallengerMinGap`; `fChallengerMargin` when the
  ranking carries no beliefs); if
  it leaves the page meanwhile, the claim lapses with it. On LoreRim's first
  run this was 17 of the 22 returns that missed their key (2026-10-06).
- **One run, not three.** The gap-filler has usually been on the returner's
  key under three seconds, so it is still locked. The move that puts a home
  claimant on its key -- in seating or the hold -- and the gap-filler it swaps
  out are marked (`SlotAssignment::seatMoved`, claims in `m_homeClaims`), and
  `SlotLocker` lets go of a lock whose item moved that way, as it already did
  for an override or Remembrance item -- but only when the destination will
  show it (unlocked, or releasing in the same pass); otherwise the old slot
  keeps showing it. Ordinary seating moves still wait out the lock. Churn
  cause `seated`.
- **What counts as leaving.** A seat owner leaving the screen, and also an
  item with no seat leaving from where it stood: the slot hold clears an
  outranked item's seat on the spot, and that item is exactly the one that
  drops off for a few seconds. Every returner's departure is spent when it
  comes back, whatever the outcome, so it is counted and logged once.
- **Not an override's own item.** A returner never claims a key whose pinned
  item is that key's seat owner (an override marking its item in place): the
  override would lose the seat and jump to its configured slot.
- **Not Remembrance.** Remembrance puts the item a press took off under that
  key, whatever the ranking says. Home keys never add an item: the ranking
  still decides what is shown; this decides where a returning item sits.
- **Measured.** The heartbeat's `returns(home= wait= away=)` counts returns to the
  displayed page, with the switch off too, so `bReturnToHomeKey = 0` gives the
  baseline from the same build. `[HomeKey]` (debug) logs each return, and why
  an item could not go home.

**The visible cost.** Pass 4 refills the slot a departure freed, so normally one
slot changes and nothing else moves. With fewer candidates than slots there is
nothing to refill with, and the gap stays where the departed item was instead of
everything sliding up. `bKeepSlotPositions = 0` in `[SlotLocker]` turns seating
off for a player who prefers the shuffle.

---

## Remembrance

`src/slot/Remembrance.{h,cpp}`. Press a Huginn key, or pick an entry on one of
Huginn's own Wheeler wheels, that puts a weapon, spell or scroll in a hand
(or swaps one ammo for another), and whatever that equip took off appears
under the SAME key for `fRemembranceDurationMs` (15 s): a one-deep undo. An
equip into an empty hand or quiver displaces nothing and starts no hold.

- **Not a recommendation.** Pass 1a places it after overrides and before
  everything else, whatever the slot's classification or `skipEquipped`.
  Pressing it ends the hold and publishes no learner reward (EquipManager and
  the Wheeler `noteSlotActivated` wiring skip the equip callback).
- **When it does not fit the key.** `sRemembranceTarget = Pressed` (default)
  shows it on the pressed key anyway, but only for
  `fRemembranceMismatchDurationMs` (5 s): a dagger a spell took off shows
  briefly on the attack-magic key. `Job` sends it to the first swap-back key
  whose class fits (the dagger to the Weapon key), falling back to the pressed
  key. Undo and release follow the hold to wherever it is shown, and a hold
  breaks that key's lock like an override.
- **Pulses before it ends**, for the last 40% of its time -- the same
  `Expiring` pulse a slot lock uses (1 s cycle, 50-100%).
- **No chaining.** Equipping the remembered item does not remember what it
  took off, so two items cannot ping-pong in one slot.
- **Captured by observation.** The press registers a pending capture;
  `Remembrance::Update` (every tick, from `UpdateSubsystems`) reads both hands
  and the quiver directly, and when the pressed item arrives, what that hand
  held before is remembered. This works the same for hotkeys and for Wheeler,
  which equips before it calls back.
- **One hand.** A two-item displacement remembers the right hand, else the
  left. Instances are not tracked: a weapon owned twice shows its
  best-scoring stack.
- **Ends early** when the item goes back in a hand some other way.
- **Undo settle.** When the item goes back in hand (the undo, or any other
  way), the key that shows it settles for 1 s: it keeps the item, without the
  "Swap Back" label, then fills once and locks (see Churn guards).
- **Always a candidate.** If the ranking dropped the item, `ScoreCandidates`
  appends it unranked with `isRememberedOnly`, which only Pass 1a may place.
- **Wins dedup.** A lock elsewhere on the same item is released in
  `ApplyLocks`, as for an override.
- For one second after a hold starts, `Update` forces a pipeline run every
  tick. The player state and the ammo registry lag the direct read, and a
  spell-for-spell swap may move no hashed state.

Churn telemetry counts a hold arriving or leaving as `remembrance`.

## SlotLocker: Temporal Stability

Prevents UI flicker from brief state oscillations by holding slot content for a
configurable duration.

**Pipeline position:** `SlotAllocator` → `[SlotLocker (stateful)]` → widget/Wheeler

SlotLocker and seating stabilise different axes and do not compete: the locker
holds a SLOT'S CONTENT for a second against the content changing, while seating
keeps an ITEM'S SLOT the same across passes. In the steady state they agree, and
seating removes lock churn — slots whose content would have shifted no longer
change at all.

```
  [Empty]  --new content-->                     [Locked]
  [Locked] --different content, lock active-->  [Locked] (hold old content)
  [Locked] --timer expired-->                   [Unlocked] -> [Locked] (new content)
  [Locked] --matching override >= break pri-->  [Unlocked]
  [Locked] --OnItemUsed(formID)-->              [Unlocked]

  Lock duration:      3000 ms (fLockDurationMs)
  Min before break:   500 ms (fMinLockDurationMs)
  Override bypass:    priority >= 50 (iImmediateBreakPriority)
  Sticky activation:  10000 ms (ACTIVATION_LOCK_MS, src/slot/SlotLocker.h:188)
```

**`ShouldLock`** (`src/slot/SlotLocker.cpp:314`) — never locks an empty
assignment; never locks at all when `lockDurationMs <= 0`; locks when the slot
fills from empty (if `bLockOnFill`), and locks on any FormID change. Re-assigning
the *same* FormID does not re-lock and does not extend the running timer.

**`ShouldBreakLock`** (`src/slot/SlotLocker.cpp:341`) — in order:

1. Timer expired → break.
2. `bOverridesBreakLock` is set, the new assignment is an `Override`, and its
   **FormID matches an active override** at or above `immediateBreakPriority` →
   break, bypassing `minLockDurationMs`. Matching by FormID is deliberate:
   without it a high-priority HP override could break an unrelated slot's lock.
3. Otherwise hold. Notably it does **not** break when the new assignment is
   empty — that is the whole point of the context window (surfacing while
   Waterbreathing is still on screen).

| Scenario | Lock status | Displayed content |
|----------|-------------|-------------------|
| New content, lock expired | Lock | New content |
| New content, lock active | Hold | Old content |
| Content changes rapidly | Hold | First stable pick |
| Matching override, priority ≥ 50 | Break | Override content |
| Item activated (Sticky policy) | Lock 10 s | Activated item |
| Item used or left inventory | Break (`OnItemUsed`) | Refills next tick |

**Post-lock dedup.** A locked slot can hold an item the allocator also placed in
another slot this frame, so `ApplyLocks` finishes with `DedupePreferLocked`
(`src/slot/SlotLocker.cpp:391`): unlocked slots whose name is held by a locked
slot are cleared, then remaining duplicates keep the first occurrence. Locked
content always wins, so a lower-index unlocked duplicate cannot evict it.

**Sticky and `OnItemUsed`.** `OnItemUsed(formID, respectActivationLock)` breaks
the lock on any slot holding that item. The inventory delta-scan path passes
`respectActivationLock = true`, so a Sticky-locked item that was just consumed
still honours its 10 s visibility window and expires on its own timer.

**Stored-view hazard.** When an assignment enters a `LockedSlot`, the embedded
candidate's `name` string_view is blanked (`TruncateCandidateViews`). It borrows
registry-owned storage that a registry reconcile can invalidate between pipeline
runs. Read the owned `SlotAssignment::name` instead — never the candidate name
out of a `LockedSlot`.

**Expiry drives a recompute.** `SlotLocker::Update(deltaMs)` is called every tick
from `UpdateSubsystems`, *not* from behind the pipeline-skip gate, so locks decay
in wall-clock time. It returns `true` if any lock expired, and the caller must
force a pipeline run so the freed slot's content actually swaps.

### Churn guards (0.23.37, 0.23.38)

Counts in this section are `[SlotChurn]` lines -- page-0 changes as the locker
made them -- in the 2026-10-11 LoreRim log, window 08:55:40-08:58:00 (119
changes in 140 s) unless another window is named, with at least three misclicks:
a key pressed while it showed one item acted on the item that replaced it a
fraction of a second later. Each key is locked for `fLockDurationMs` after every
change, but eight keys coming free at different times changed the page about
every second. The combat lock changes that policy in combat; the other guards
take the misclick out of it and close the gaps. Settings under `[SlotLocker]`;
the open-wheel rule has none.

**Combat lock** (`fCombatLockDurationMs`, default -1 = freeze, 0 = use
`fLockDurationMs`, else up to 120000 ms; `src/core/CombatLock.h`, wired in
`SlotLocker`). While the player is in combat a key locks for this long instead
of `fLockDurationMs`, and a freeze has no timer. "In combat" is the game's flag
(`StateManager::IsInCombat`) unless no enemy has been tracked for
`fCombatNoEnemyReleaseSec` (default 5, 0 = off; `Core::CombatPresence`, fed the
count the GameState `Enemies:` bucket uses): the flag can stay up for minutes
after the last kill (09:23:56 last enemy, 09:26:05 flag down). The result is
pushed every tick by `SlotLocker::SetInCombat`. At combat onset every key on a
normal lock becomes combat-locked on the item it holds
(`Core::ConvertsAtCombatOnset`, 0.23.38); before, it kept its 3 s timer, ran
out 1-3 s into the fight and was refilled (2026-10-11 12:40:04, 12:59:32,
13:01:02, 13:18:46). Keys holding an override or Remembrance item keep their
own rules, an undo settle ends on its own time, and a Sticky activation lock
keeps its 10 s (its item may be a potion drunk to the last, which the inventory
scan's Gone does not free under that lock; a combat lock would show it all
fight); the sweep locks what follows it. The challenger margin never
reaches a combat-locked key; only these change it (and the combat upsert,
below):

- its item is gone: `OnItemUsed(..., UseKind::Gone)` -- the inventory scan
  passes `Gone` only when none is left (`StillCarried`), weapon departures and
  stale stacks always; a use with more left (`UseKind::Used`, the Wheeler
  activation and a consumption from a stack) does not free it. Checked on
  every run as well (`RunContext::probeItem`): a spell or shout the player no
  longer knows (and that this run did not score) is gone;
- its item is now equipped / worn and the key holds no Remembrance or override
  item (pressed into an empty hand, equipped from the inventory) -- unless the
  allocator still places it there;
- an override placed on that key (urgent ones at once, lower after
  `fMinLockDurationMs`). An urgent override (>= `iImmediateBreakPriority`)
  takes the key even with `bOverridesBreakLock = false`, or a freeze would hide
  it all fight;
- a Remembrance hold on the key the player pressed (`RunContext::
  remembranceOnPressedKey`; a `sRemembranceTarget = Job` hold on another key
  waits);
- the end of the override or hold the key itself shows; and when the same item
  stays but stops (or starts) being an override, the key is re-locked as what
  it is now (`CombatLockBreak::Restyle`), so an ended override does not keep
  its urgent styling, Wheeler label and `[O]` selection flag.

A spell the affordability filter drops stays on its locked key (the lock
re-shows it whatever the candidate list says) instead of leaving and coming
back with the magicka. A seating move (home key, re-seat) does not release a
combat lock, so items do not move between keys. At the end of every run in
combat, every key showing an item that is not locked is locked; empty keys
still fill. When combat ends, combat locks become normal locks with
`fLockDurationMs` counted from then (`RemainingAfterCombat`). A frozen key
shows the Wheeler lock-timer prefix without a countdown (`LockTimerLabel`).
A held key -- combat or normal lock -- keeps its ITEM but takes this run's
numbers (`Core::PlanHeldRefresh`, same form and stack): from this run's scored
row (data, utility and score -- no score from a Remembrance-only row or onto a
pinned key), else from the item's current data as the generator gathered it
from the registries this run BEFORE any filter (`CandidateGenerator::
FindGathered`, through `RunContext::lookupItem`; data only: the potion just
drunk is on cooldown and, at full health, filtered, and the scorer never sees
it), else for an override key from the override's own candidate. This holds
for every kind of held key: a normal lock, the combat freeze, the Sticky
activation lock. An override key takes the override's own current candidate
first (only OverrideManager's candidates carry `overrideReason`, the "Low HP" /
"Poisoned" label), and whatever the source the stored reason is kept when the
new data has none. Under the combat lock a soul gem the gather no longer
offers (a reusable gem emptied: its count does not change) counts as gone. So the stack
count, staff charge and ammo count on the widget move as the player uses them.
An item nobody gathered this run (gone -- the Gone path frees the key) keeps
its stored data. The equipped check
matches the stack when the key names one (`EquippedInstanceMatches`): the twin
of an equipped dagger keeps its key. A combat lock forces one pipeline run when
it turns `fMinLockDurationMs` old, so a non-urgent override waiting on that
minimum is placed then. A seating or override move does not release the source
key toward a pinned destination whose own lock will not let go this run (the
item would be shown on no key). `fCombatNoEnemyReleaseSec` counts enemies within
detection range (about 2048 units): a distant archer or a circling dragon thaws
the keys, and they lock again when it returns. Changing
`fCombatLockDurationMs` mid-fight affects locks taken after the change.

**Wildcards in combat** (0.23.40; `Core::DecideCombatOnset`, `LockForFill`,
`CombatSweepLocks`, `StepWildcardsForCombat`). A wildcard is an exploration pick,
and under the freeze it held its key all fight: a mage's never-equipped Iron
Dagger, rolled at 08:55:51, was converted at onset (08:56:04) and combat-locked
again when it came back (08:57:50, 2026-10-12). Now a key whose lock holds a
wildcard is released at onset instead of converted (a Sticky activation lock or
an undo settle on one keeps its own short timer), `SetInCombat` forces a run
when one is on screen, a wildcard fill takes the normal lock and never the
combat lock, the sweep skips a wildcard, and `WildcardManager` places none
while the locker counts the player in combat (`SlotLocker::IsInCombat`, the
`CombatPresence` flag, passed as `WildcardPage::inCombat`): it rolls none,
swaps none into the ranking, and drops every page's cached ones. On the first
run after the fight the refractory restarts on every page
(`Core::StepWildcardsForCombat`), so no wildcard lands on keys that just
settled. Otherwise wildcards are untouched.

**Uid-less gear on a wheel page** (0.23.40; `src/core/WheelUidGate.h`,
`src/display/WheelUidFilter.h`). Wheeler cannot show a weapon or armour with no
ExtraUniqueID (`WheelSync::RequiresUniqueID`), and a plain stack never
equipped, tempered or enchanted has none. While Wheeler is connected and the
page has a wheel of ours, the page is allocated without those rows (the
display page in `PipelineCoordinator::AllocateAndLock`, the others in
`WheelerBackend::Push`), so the key takes the next item and the widget and the
wheel agree. The gate waits for `WeaponRegistry::HasInstanceDetail()`: for
about a second after a load every weapon reads uid 0 until the primed
reconcile reads the extra lists, and filtering then would empty the page of
weapons and bring them back. A lock on such an item (taken in that second, or
before Wheeler connected) is released at the start of the run
(`RunContext::unshowable`; `[SlotChurn]` cause `unshowable`), the wildcard
roll skips such rows (`WildcardPage::hideUidlessGear`), and a cached wildcard
whose rows all read uid 0 is dropped rather than left blocking a re-roll
(`Core::FateOfCachedWildcard`). The gate's stamp is `Core::InstanceDetail`;
the pass that opens it forces a re-allocation. The scored list itself is not filtered:
locks, telemetry, `hg recs` and the selection log still see the item. An item
equipped once gets its uniqueID: while a page hides uid-less gear, a player
weapon equip whose form the registry holds as uid 0 (and not by the event's
uniqueID) requests a reconcile on the next tick (`WeaponDepartureListener`,
`Core::ShouldRequestEquipReconcile`: only while
`SelectionLogV3::IsInventoryExtraReadable()`; once per stack per load, an
event without a uniqueID at most once per form per 2 s), and the item is
eligible from that pass. Without Wheeler no request is made.

**What reaches the player is registered at once** (0.24.62, with or without
Wheeler). The registries added a form the player did not carry before only on
their 30 s reconciles -- the 500 ms delta scans follow tracked forms' counts
and never add one -- so a weapon, potion, poison, food, soul gem or scroll
picked up, looted, bought, taken or crafted could not be recommended for up to
30 s, and its first pick from the inventory menu was logged as a reach-in
(`case=A filtered_by=not-gathered`) for something Huginn could not have known.
`WeaponDepartureListener`, the container-change sink, now routes an arrival
(`Core::InventoryArrival`; only while `SelectionLogV3::IsInventoryExtraReadable()`):
a weapon, or ammo of a type the registry does not track, asks for the weapon
reconcile, which the update loop runs on the next tick unless a weapon
reconcile ran less than 500 ms ago (a tracked ammo type asks nothing: one
reconcile per new type, never one per arrow; nor does any type while the
ammo registry is full); an alchemy item, soul gem or
scroll makes that registry's next delta scan also register the forms it finds
untracked (adds only; the scan runs every 500 ms anyway). One flag per
registry: a Take All is one pass. A full item or scroll registry warns once
per time it fills, not per scan. A weapon departure is gated the same way
(a load's own passes and the primed reconcile read what left in the
window), and every flag is cleared at `kPreLoadGame`, so no request runs a
degraded reconcile in the post-load window and cancels the primed retry. A
pass that adds a form marks the page dirty and the same tick's pipeline
gathers it; both run in a pausing menu, so the inventory menu sees a new
weapon a tick after it arrives, an item within 500 ms.

**A plain stack gaining its uniqueID is not a departure** (0.23.40,
`Core::ClassifyRemovedStacks`, with or without Wheeler). A reconcile that
removes (form, 0) used to report it to `OnItemUsed`, whose uid 0 means every
lock on the form: the Sticky, combat and settle locks of the key the player had
just pressed let go, and the key refilled. It is an upgrade instead when a
uniqueID of the form was added by the same pass (the equip) or the record was
degraded -- written by the post-load scan that could not read extra data
(`InventoryWeapon::degraded`). Then nothing is released, and the locks and the
allocator's seats, home keys and claims naming (form, 0) are re-pointed to the
new uniqueID when it is unique (`SlotLocker::RekeyStack`,
`SlotAllocator::RekeyStack`): the key keeps its item and its lock. This changes
the 30 s reconcile and the primed reconcile after every load too, Wheeler or
not -- a deliberate improvement. Any other removal is a departure, even with a
tempered copy of the form still carried (the plain dagger sold), and is
released exact-stack (`SlotLocker::OnStackDeparted`, `Core::LockMatchesStack`):
uid 0 there matches only a lock naming uid 0, so the tempered copy's key keeps
its lock. Every other `OnItemUsed` caller (potions, ammo, a Wheeler activation)
keeps "uid 0 = the whole form". Armour is not re-pointed (the apparel registry
reports no departures). Apart from these reconcile rules, play without Wheeler
is unchanged: nothing is hidden, and `EquipManager` equips a uid-0 weapon by
its base form.

**Combat upsert** (`fCombatChallengerMargin`, default 1.0, below 0 = off;
`fCombatWantedSec`, default 1.5; `fCombatUpsertCooldownSec`, default 0 = no
limit; `src/core/CombatUpsert.h`, wired in `SlotLocker::ApplyCombatUpserts`,
after dedup and before the combat sweep; 0.23.38, this rule since 0.24.29).
In a fight every key holds its item until a challenger is clearly better: its
score beats the item on the key by `fCombatChallengerMargin`
(`s(challenger) - s(item on the key) > margin`, belief or not), and it has
been wanted -- on the memoryless page and on no key -- for `fCombatWantedSec`
without a break (`Core::CombatWantedClock`, cleared when combat ends; time the
game spends suspended, alt-tab or the console, does not count). Time
an item spends wanted while a key shows it does not count: an item knocked
off a key starts its wait when it leaves. The clock moves only on a pipeline
run, and a quiet fight skips runs, so each combat run names the next time a
waiting challenger's time gates all open (its wait, its recent departure, the
page spacing, the wheel-close hold, a key's press grace or cooldown;
`Core::NextUpsertWakeMs`), and `PipelineCoordinator::NeedsForcedRun` forces
one run then (`SlotLocker::CombatUpsertWakeDue`; 0.24.29, review of #254). A
challenger whose gates are already open schedules nothing: only a change the
hash sees can change its verdict. The memoryless page is the page
this run's ranking alone builds (`core/SlotAllocStateless.h`; `SlotAllocator`
builds it as `memorylessOut` while the lock is in combat, `SlotLocker::IsInCombat`,
in place on the input it hands the D2 shadow, which then takes it as its page
B). Without that page the allocator's page stands in. A key whose item an
active-buff filter dropped this run (`Core::Filter::IsActiveBuff`: the Resist
Fire just drunk, its buff running) is covered: it has no score this run, only
the one it was locked on, so it takes any challenger past the wanted clock,
ahead of the keys that need a lead. A key whose item another filter dropped
(unaffordable, equipped, on cooldown just after use, a heal at full health)
keeps the score it was locked on. Why one fixed line (2026-11-09): the line before
it was R9's challenger rule at 0.995 (z 2.576 x sigma_Delta); with sd 2-3 on
both items it asked a lead of about 7, so keys held items ranked 45th-167th
through whole fights while an answer such as Resist Fire waited for the end,
and patches on it (stale keys at 0.8, then 0.95, once per key per fight)
either churned or held. A replay of that evening's 31 fights put this line at
about 8.5 changes a minute (the freeze was tuned to about 9), 4.4 s from
wanted to shown, and no press on an item it had moved; the wanted clock does
most of that work, as half of the page's wants are gone within a second or
two. It is measured against the item ON the key -- this run's score if it was
scored, else the last score the key had -- never against the allocator's
seating, which keeps reshuffling behind the locks. Challengers are the
memoryless page's ordinary picks (not override, Remembrance or wildcard) that
no key shows (by item or name) and that are not equipped (the locker cannot
see `bSkipEquipped`), on a key whose class they fit
(`SlotClassifier::Matches`). Never a challenger: an item that left a key less
than max(`fCombatUpsertCooldownSec`, 3 s) ago (`Core::CombatUpsertMemory`):
the home-key move as two changes in 0.1 s (verifier, #208). An item an upsert
displaced may come back after that, if it beats the key's item by the margin
again. At most one upsert per page per run, and 3 s apart
(`kCombatUpsertPageSpacingMs`): a context flip can put several keys past the
line at once, and the spacing shows them one at a time, each past the press
grace and the double-tap window. A lead of `fCombatUpsertSkipSpacingLead`
(default 3.0, 0-20; off at 0 or at or under the margin; 0.24.41) lands inside
the spacing, at least 1 s after the page's last upsert
(`kCombatUpsertSkipFloorMs`), unless another key already shows the
challenger's answer (the effect column of its explanation term,
`AnsweredOnAnotherKey`; the key it replaces does not count): then the key asks
its next fitting challenger, which may answer something else. A covered key
asks no lead, so it waits out the spacing. The log line then ends `, inside
the page's spacing: lead >= 3.00`.

**One answer per page in a fight** (0.24.42, `core/CombatUpsert.h`). An item's
answer is the first specific effect among its explanation terms, the largest
first, that adds to its score (`AnswerOf`: `resist_fire`, `restore_magicka`,
`restore_health_other`, `damage_health_frost`); a family, modifier, item
feature or weapon / armour stat column says how, not what, so an item
explained only by `kind_spell` has none and is never held back. Gear -- a
weapon or staff, ammo, apparel, a torch -- has none either, enchanted or not:
a fire blade would otherwise block every fire spell. An override's key
counts: the effect its condition asks for (Critical Magicka `restore_magicka`,
a badly hurt follower `restore_health_other`, drowning, poison), else its
item's terms from this run's ranking; a pinned item this run did not rank (a
Remembrance-only row), its largest specific effect in cap(i) (`AnswerOfCap`;
columns do not share a scale, so the last resort). No
upsert, inside the spacing or not, puts an item on a key while another key
shows its answer; the key it replaces does not count, so a stronger resist
can replace a weaker one, and a blocked challenger lets the key ask its next
fitting one; in a plan of several picks, a pick's answer counts for the next.
And a key that changes in a fight for any other reason -- an
override or a Remembrance hold ending, an override's expiry handing back the
old item, a dedup refill, a pre-combat lock running out -- to an ordinary item
whose answer another key shows takes the best item that does not repeat one
instead: from the same source page as the upsert, on no key, not equipped, not
just off a key, wanted for `fCombatWantedSec` as a challenger is (in a fight
younger than that, for the whole fight: the wanted clock starts over at each
onset), fitting the key's class, and scoring no lower than the page's weakest
ordinary item on another key (`SlotLocker::ApplyOneAnswerRefills`, `PickOneAnswerRefill`; before
the upsert, so the swap is that run's one change). The better changing key
goes first, and a changing key counts against the others only once settled,
so of two new keys with one answer the better keeps its item. Nothing else
fits: the key keeps what it was given. Overrides and Remembrance items are
placed on purpose and never swapped; keys that held their item into the fight
are not reshuffled unless they repeat an answer (below), nor is a page the player just switched to, the first run
after a load, or a key an override or Remembrance hold is waiting for. The
change keeps its own cause in `[SlotChurn]` (expired, remembrance, ...): the
refill chooses the item, not whether the key changes. One info line,
`[SlotLocker] Slot N one answer per page: 'Old' -> 'New' (s=... vs ...;
restore_magicka is on slot M)`. When nothing fits, a debug line says why: of the
source page's items, how many are on a key or just off one, wanted too
briefly, of another class, under the floor, or repeat an answer. A refill is
never an item a key showed going into the run (one an override or a hold's end
displaced this run does not jump keys). The same effect cast at someone else
is another answer (`AnswerAtOthers`): a Resist Fire potion for the player and
Fire Shell on Target for the follower may share a page; two attack spells of
one element are one answer. A key that did not change is refilled too when it
repeats an override's answer, checked every run while it does, or any key's on
the fight's first run, a page carried into the fight (`OneAnswerChecks`; its
"stays" line is written once per item); of two keys with one answer the one
already shown keeps it over a newcomer, then the better. Not every run against
any key: an answer is read from the run's top terms, which move, and Fracture
and Ice Spike read as one answer for a moment, so a key neither had changed was
refilled with a worse item and upserted back seconds later (2026-11-30
20:44:42, 21:00:15). Checked only against an override, and at first only on its
arrival, Critical Magicka's potion took key 2 on 2026-11-30 while key 8 showed
another magicka potion all fight, a repeat with no option old enough yet stayed
12 to 22 s, and a page carried into a fight kept its repeats. Against a fire mage (2026-11-29) the page held
three or four fire resists and two or three magicka potions, none pressed.

<a id="combat-upsert-class-cap"></a>**The class cap in a fight** (0.24.68,
`Core::UpsertClassCap`, `PlanCombatUpserts`). On a Regular key both scores are
weighed after the class cap, as the fill and the hold weigh them: the
challenger at `ClassCapTerm` of its class on the page's other keys (the key it
would take does not count, so a poison replacing a poison pays for the others
only), the item on the key at the term of its rank by score within its class
on the page (a higher score, or an equal one on a lower key, ranks first), as
the hold ranks its holders. Every non-empty key counts, an override's and a
pinned item's too; a key with a job pays nothing. Each key asks its fitting
challengers in the order of their capped score, so it passes a capped poison
for the best item of another class, and the picks are ordered on the capped
score. With a discount of 0, an item on a key past its class's free count
takes any finite challenger, and a challenger past it never takes a key.
Before it the upsert compared raw scores, and on 2026-12-16 (19:19-19:20,
LoreRim) upserts put a poison or an oil on all eight keys at leads of
1.01-1.63, each a different answer, so one answer per page let them through:
Damage Stamina over the bow with three poisons shown (-0.69, lead +0.90 after
the cap), Silence with seven (-3.47). The log line then ends `; class cap
-0.693 vs +0.000` (the challenger's term, then the item on the key's).

The upsert: none in a run where any key of the page
changes (one visible change per run; checked for the whole page before the
per-key gates); since an item only leaves a key that changes, that also stops
an item an override displaced this run from upserting another key in the same
run. A page switch clears each key's upsert cooldown and press record.
Each open key asks its best fitting challenger (by score): under one fixed
line a lower score cannot clear what the best one missed. The keys' picks are
paired greedy, covered keys first, then (0.24.41) the higher challenger score,
the item the ranking wants most, and only then the widest lead
(`PlanCombatUpserts`): by lead alone two Fortify Jump potions replacing weak
items went ahead of Featherfall at a cliff (2026-11-28). A challenger whose
answer another key shows is passed over (0.24.42, above).
Never on a key showing
an override, a Remembrance item or a wildcard, that the allocator wants for an
override or Remembrance item this run (a non-urgent override waiting out
`fMinLockDurationMs`: an upsert first would be two changes and would restart
the wait), with an active hold of its own, changed less than `fPressGraceMs`
ago, pressed less than max(`fPressGraceMs`, 500 ms) ago, or upserted less than
`fCombatUpsertCooldownSec` ago; never while the Wheeler wheel is open, nor for
max(`fPressGraceMs`, 500 ms) after it closes (`WheelClosedRecently`, stamped by
`RestartLocks`): the widget is back and the player reaches for a key. Presses are noted by `SlotLocker::NoteKeyPress` at hotkey down
(holding the key for the hold threshold + 100 ms), at key up (the double-tap
window + 100 ms), so a pending hold or tap never acts on an upsert even with
`fPressGraceMs = 0`; when the press acts; and on a Huginn-wheel activation.
The 500 ms floor is the default of those two. The new item is combat-locked
like any other. One info line each, `[SlotLocker] Slot N combat upsert:
'Old' -> 'New' (s=+a vs -b, lead +d > 1.00, wanted 1.6s)`, or `its need is
covered` in place of the lead; `s=` are the raw scores, the lead is after the
class cap, and a cap on either side adds `; class cap -c vs -k` (0.24.68).
The change counts as `upsert` in `[SlotChurn]` and the heartbeat.
Replayed on the 2026-10-11 12:05-13:27 log (11 fights, 15.7 min in combat, 105
page-0 changes), before the page limit and the departure rule: about 32-36
upserts at 3 (2.0-2.3 a minute) and 69-71 at 2. An upper bound: the log has the
frozen items' scores only when some line printed them, often from a moment they
lost, and minutes old.

**Swap Back undo settle** (`src/core/UndoSettle.h`, `SlotLocker::
SettleAfterUndo`, called by `Remembrance` for the undo and for a held item back
in hand; 0.23.38). The first fill after an undo is made against state that has
not caught up (the 2026-09-28 Skooma case), so the key used to follow the
allocator unlocked for 1 s (`kSettleMs`), and in combat changed two or three
times in it (12:45:03.1-03.6: Circle of Strength -> Staff of the Flame Atronach
-> Raw Canine Meat in 0.45 s; also 12:54:53, 12:55:15, 12:56:20, 13:01:40). Now
the key showing the undone item holds it for the settle, re-typed as an ordinary
item so the "Swap Back" label goes on the next run as before; when the settle
runs out the next run fills the key once and locks that fill even if it is the
same item (`LockThisFill`; a combat lock in combat). An urgent override or a new
Remembrance hold still takes the key meanwhile (the normal lock's rules); a use
of the item (Wheeler reports the undo as one) does not end it, its being gone
does. The settle replaces whatever lock the key has, the Sticky activation lock
included (Wheeler takes it just before reporting the undo; the old per-tick
release let go of it, and kept it would show the undone item for 10 s); a key
whose lock holds the item without showing it is unlocked; a second report of
the same undo changes nothing, also after the settle ended, within
Remembrance's 1.5 s match window (a late Wheeler callback), unless Sticky's
activation lock now holds the undone item. Only that late report uses the
window: an undo that ends an active hold is always a new undo and settles,
even 1.5 s after the last one. The same rule out of combat: the change it
saves is the same misclick hazard. The accepted cost, under every policy: the
just-equipped item stays up, unlabelled, for the full second instead of a stale
pick.

Override evaluation no longer depends on lock expiries: the pipeline also wakes
whenever a raw vital crosses an override's own activation or release threshold
(`Core::OverrideZone`, `PipelineContext::overrideSignature`). Before, the shipped
35% thresholds sit inside the Low bucket, and a fall from 39% to 30% woke the
pipeline only because something else (in combat, mostly a lock expiry) did.

**Post-lock dedup** (`src/core/DedupRules.h`). An override or Remembrance item
is never cleared for a non-pinned copy of its name (a frozen key on another
form with the same display name used to win "first seen" and hide the potion
all fight), and between two pinned copies an override beats a Remembrance item
wherever it sits; a non-pinned copy of a pinned item's name goes; a locked key that
already showed the item (the incumbent) beats a newcomer; an unlocked copy of a
locked key's name goes; otherwise the first stays. The refilled slot is locked.

**Changes under 3 s after the same key's previous change** (19 of 119; window
09:16:40-09:24:10: 29 of 257):

- *Seating moves* (8 and 12): `lock released: its item moved to seated slot`.
  Expected outside combat (a home-key return moves in one run); under the
  combat lock they wait.
- *"Override" breaks of another key* (1 and 3): Remembrance holds taking their
  own key; `ShouldBreakLock` labelled every non-timer break "override". It now
  returns the reason (`BreakReason`) and the log names it. An override breaks
  only its own key (in-game test `RunSlotLockerOverrideScopeTest`).
- *The player's own press* (`manually unlocked` + Remembrance): expected.
- *Dedup refills* (1 and 2): shown but never locked, changed again 0.1-0.7 s
  later. Now locked (rule above).
- On the widget, a key that changed while the Wheeler wheel was open (the
  widget is hidden then) was first seen at the close with part of its lock
  spent; on the push timeline that adds about 3 more per window. The wheel
  close now restarts every lock (`SlotLocker::RestartLocks`).

**Press grace** (`fPressGraceMs`, default 600, 0 = off; `src/core/PressGrace.h`,
wired in `EquipManager::EquipSlot`). A hotkey whose key changed less than that
long before the key went down, or while the tap waited out the 300 ms double-tap
window, acts on the item shown before the change, if it is still usable (an
eligible candidate on the last run and, for inventory items, still carried).
Never when the key now shows an override (`SlotContent::isOverride`): the urgent
item is what the press gets; grace back TO an override that just left is
allowed. `EquipManager::SetSlotContent` records each key's previous item and
change time; the InputHandler passes the gesture's first key-down time. It does
not apply when nothing was shown before, when the player's own press on that
key preceded the change by at most 2 s (a Remembrance swap-back: pressing again
swaps back), or across a page switch. Everything downstream -- the Remembrance
note, the equip and the selection credit -- concerns the item actually used.
One info line when it fires: `[Grace] Page P slot S: pressed X, shown Yms ago;
using previous Z`. Not covered: Huginn's own Wheeler wheels (Wheeler equips its
entry before it calls back), and shouts (not an inventory form; the usability
check refuses them, so a shout is never the previous item acted on).

**Hand equip gate** (0.24.26; `src/core/HandEquipGate.h`, `src/input/HandEquipGate`).
A press whose item goes into a hand (spell, scroll, weapon, staff, torch, shield) does
its bookkeeping in `EquipSlot` at the press -- the press grace above, the
Remembrance note on the page pressed, the selection, the own-press note -- and
then parks the equip (form and stack captured at the press, one pending: a new
press replaces it and withdraws its selection, or hands it over when it is
the same item). The PlayerCharacter::Update hook, on the main thread, equips
it as soon as the checked hands' magic casters are idle -- both hands unless a
right-hand equip leaves the left alone -- and never interrupts a cast: one
still going 3 s after the park drops the press; caster states 7-9 hold it at
most 250 ms (both on the game clock, so slow time and pauses stretch them).
Outside gameplay the pending equip is dropped and a selection the press
opened is withdrawn (a weapon swap half done is finished instead, unless a
save loads, and a press that arrives meanwhile is dropped rather than replace
it). While it waits, its form's
selection is held undecided (`core/SelectionGate.h`); when it goes, the
confirm window, the press's Remembrance capture (`Remembrance::RearmCapture`)
and the own-press note restart from the equip. After the equip, while drawn
(kDrawn) and with both casters idle, the hands are redrawn as Wheeler-Refined
does (`[Equip]
bRedrawAfterHandEquip`). Potions, food, poisons, ammo, other apparel and soul
gems act at once, as before. If the hook stops ticking with an equip parked
for 5 s, an error line says so and the keys equip inline until it runs again.
The slot keys themselves do nothing, and are not consumed, in a loading
screen, the main menu, a pausing menu or a menu that takes the controls -- the
favourites menu (which does not pause), dialogue, crafting, by each open
menu's flags, read on the main thread (`SlotKeysBlockedBy`, `ObserveMenus`).

**Bucket hysteresis** (`fVitalBucketHysteresis` default 0.03,
`fDistanceBucketHysteresis` default 0.1; `src/core/BucketHysteresis.h`, wired in
`StateEvaluator`). The HP/MP/SP level and the closest-enemy distance band feed
the GameState hash that wakes the pipeline, key UsageMemory's recency boost,
and feed PotionDiscriminator's "resource low" multiplier
(`PotionDiscriminator.cpp`, `state.health <= VeryLow` and the like), which now
stays on until the vital is 3 points past 25%. 85 of the 91 state transitions
in the window were MP or distance moves. A recovering vital moves up a level
only `band` past the boundary; one falling from above a boundary moves at the
boundary itself, but one that falls back after recovering less than the band
(8% -> 12% -> 9%) never left the lower level, so the second fall is no hash
change. No override depends on that: overrides read raw vitals and the pipeline
wakes on their own thresholds (above). The distance band is symmetric, a
fraction of the boundary distance. The pipeline commits the remembered buckets
(`EvaluateAndCommit`, once per run); the equip capture reads them without
moving them. The target digest keeps the raw band (it only opens the outer
skip gate). The context weights and the learner's features read raw values.

**Open-wheel writes** (`src/core/OpenWheelWrites.h`, wired in
`WheelerBackend::Push`). The Wheeler push skips while the wheel is open unless
an urgent override is up (priority >= `iAutoFocusMinPriority`, 50: critical
health 100, magicka 70, stamina 60). That bypass used to write every entry of
every page into the open wheel; 15 of 45 wheel opens in the 2026-10-11 session
had such an override. The gate and the auto-focus use the highest urgent
override that carries an item (`TopUrgent`), so critical health with no potion
over critical magicka with one still reaches the open wheel. While the wheel is
open, only the entries of urgent overrides (`UrgentEntries`: every override at
or above the threshold, not only the top one) are written, on every page; every other entry gets what the wheel
already holds (`WheelSync::GetCachedPage`), so its diff writes nothing. The
auto-focus is unchanged, and the close re-runs the pipeline, which writes the
full page. One debug line per entry written while open:
`[WheelerClient] open-wheel write page P slot S: X`.

---

## Wildcard System

*Rewritten in R10 (0.24.3), map Phase 8: wildcards by uncertainty.*

A wildcard is "Huginn isn't sure about this one": an item the page does not
show, put on a key for a while so the learner hears whether the player wants
it ([doc 9](9-context-as-learner-input.md#exploration-uncertainty-ranked-wildcards)).

**One wildcard key per page.** `Core::SlotAlloc::SeatOf`
(`src/core/SlotAllocCore.h`) names it: the last key in fill order
(`PriorityOrder`: lowest `iPriority`, ties to the higher slot index) of those
with `bWildcardsEnabled`, never the first key in fill order. On the shipped
pages that is key 8 (the Jobs page already called key 8 "Wildcard"). A page
whose only wildcard-enabled key is its top one, or a one-key page, has none.
`[SlotSettings] Page N '...': K slots, wildcard key S` names it at load;
`SlotAllocator::GetWildcardSeat(page)` is the same rule.

**Placed, not swapped.** Until R10 (0.24.3) a wildcard was swapped up into a rank
position, and the slot hold and the fill carried special cases for the swapped
row (it scored low by design, so the hold had to exempt it; the class-capped
fill had to keep its position). Both special cases are gone. The allocation
core has passes of its own:

- **PASS 1w** (after overrides and Remembrance, before the hold and the fill):
  the page's cached wildcard is pinned on its seat (`Kind::Wildcard`, which
  `SlotState::IsPinned` now includes: seating never moves it, it claims no
  seat). An override or a Remembrance hold on the seat, or showing the item,
  wins the run (`PinFate::SeatBusy`, kept); a seat that no longer takes the
  item (its class; equipped under skip-equipped -- the player has it in hand)
  refuses it (`PinFate::Refused`, the manager drops it).
- **PASS 4p** (after the refill, seating on): the seat's owner. Pinned before
  the hold, the wildcard keeps its seat's owner out of it, and the hold keeps
  that owner from challenging any other key (a displaced owner, as with an
  override). With the other keys held it had no way back on the page, even as
  the page's best row: with seating, which row owns the wildcard key is
  whatever got there first, and R9's challenger rule keeps it there. So an
  owner the page does not show, while it outranks the weakest ranked row on a
  key that takes it, moves to that key and the weakest row leaves instead
  (`RehomeSeatOwner`, `RehomeFor`; each after the class cap, as the hold weighs
  a holder). The old engine kept the top pick out of the wildcard's reach
  ("slot 0 is always excluded"); this keeps that promise for any row that
  would otherwise be shown.
- **PASS 4w** (on the finished page, before the seating record): the roll.
  The pool is every ranked row the page does not show (by formID and by name)
  that the seat takes -- every item type; the old same-type draw is gone. Each
  row weighs

  ```
  w_i = rel_i * sd_i,    rel_i = logistic(mu_i - mu_cut)
  ```

  with mu the choice score, sd its posterior standard deviation, and mu_cut
  the score of the row the wildcard puts off the page, so rel is the model's
  own probability that the player prefers the row to what the page would
  show. That row is the seat's occupant, unless the occupant outranks the
  weakest ranked row on another key that takes it: then the occupant moves to
  that key and the weakest row leaves (`RehomeFor`, as in PASS 4p), and mu_cut
  is its score. One key changes besides the seat; the `[Wildcard]` line says
  `its item moved to key J`. P(roll) = base + (max - base) * min(1, max_i w_i / 0.25)
  (0.25 = an item tied with the cut at the prior sd of b, 0.5). The draw is a
  mixture: `fUniformShare` uniform over the pool, the rest in proportion to w.
  The row drawn takes the seat. The row that left is remembered as departed,
  and home keys bring it back when the wildcard ends; a moved occupant keeps
  its claim on the seat (it is on screen) and goes home then too.
- **Slot locks** (`PipelineCoordinator::AllocateAndLock`, from
  `SlotLocker::GetLockSnapshot`). The roll runs before `ApplyLocks`, and a
  locked key shows its locked item whatever the allocation says. So a roll
  waits while the seat's lock still holds (not spent: the next unlocked run in
  the window rolls), and every form a lock holds on the page is kept out of
  the pool (`WildcardIn::heldForms`), and since 0.24.6 every name
  (`WildcardIn::heldNames`): the post-lock dedup compares names, so it would
  clear such a wildcard as a second copy, and the rows just under the cut --
  the likeliest draws -- are the ones that just left a key and are still held
  there. The move above passes over a key whose row a lock holds.
- **Counted once shown (0.24.6).** `WildcardManager::Commit` runs after
  `ApplyLocks`, and a draw counts only if the page shows it on the seat
  (`Core::Wildcard::DrawnShown`: the seat is the wildcard, that stack). One the
  locker kept off -- a lock kept or taken inside `ApplyLocks` itself, the one
  case the exclusions above cannot see -- is not cached, not logged, not
  counted in `rolled=`, and does not spend the window's roll
  (`CommitFate::NotShown`, a debug line); the next run in the window rolls
  again, as after a page race. Before 0.24.6 `Commit` ran before
  `ApplyLocks` (R10's verifier), so such a draw was cached for its cooldown,
  logged and counted although the player never saw it.

The math is `src/core/WildcardPick.h`; the host tests are
`tests/core/WildcardTests.cpp`. Rows with no sd (the fallback ranking, no
bootstrap) weigh 0 and the draw is uniform.

**What lands on the list** (doc 9): items never picked and items whose battery
ran down (b back at its prior N(0, 0.25)), pairings with little evidence
(theta's variance where an active need meets the row's effects), newly gained
spells and items (below) -- all through sd; and only those close enough to the
page to matter, through rel.

**The discovery boost (0.24.14).** A newly learned spell has no b, so up to
0.24.13 its sd carried b's prior sd (0.5) -- the same as each of the hundreds
of items the character carries and has never picked, so nothing set it apart.
Now an item the player newly GAINS during play draws with b's variance
multiplied by

    m(age) = 1 + (M - 1) * 2^(-age / H)      age = play seconds since the gain
    sd_w   = sqrt(var + (m - 1) * var_b)     var_b = b's variance as read now

(`[Learning] bDiscoveryBoost = true`, `fDiscoveryBoostVarMult` M = 4,
`fDiscoveryBoostHalfLifeSec` H = 3600; hot-reloadable; `core/DiscoveryBoost.h`,
host-tested in `tests/core/DiscoveryBoostTests.cpp`). At the gain its b's sd
is twice the prior's (1.0); after an hour of play the multiplier is 2.5, and
the boost is dropped once m - 1 < 0.01 (8.2 hours at the defaults, about b's
useful life) or at the item's first pick, whichever comes first. With b's part
dominating the row's sd, a new item weighs up to twice what an equally
relevant never-picked item weighs, and it lifts P(roll) as an unknown item at
the edge of the page does (its w reaches wRef at rel 0.25 instead of 0.5).

- **Gained** means: a `TESContainerChangedEvent` puts a form into the player's
  inventory from anywhere else (picked up, bought, looted, crafted, given),
  or the spell registry adds a spell in play (`SpellRegistry::TakeNewlyLearned`,
  `LearnedAt`'s meaning) -- and the form is not in the character's seen set.
  Not gained: anything present when a character or a save loads (the load
  primes the seen set with the inventory's entries and base container, the
  registry's spells and every form b holds an entry for, without a boost;
  gains arriving while a load is under way are dropped; a chest's contents
  with no b entry cannot be primed, so on the first load with DISC such an
  item reads as new when it comes back), a count change of a form already seen, or a form gained again
  after it left (sold, used up, a spell removed and re-added). The seen set is
  never pruned; b's forget pass returns an unused item to its prior, and that
  item is not new.
- **The wildcard only.** The row's score variance (`ScoredCandidate::ChoiceParts::var`),
  the challenger rule's sigma_Delta, the summon upgrade gate and the logged sd
  stay the unboosted posterior; only `SlotSnapshot` reads `WildcardVar()`
  for the draw's `sd`. A boosted sigma in the challenger rule would work
  against discovery: c takes i's key only when mu_c - mu_i > ln m +
  z sigma_Delta (z >= 0), so a larger var(b_c) makes a new item take a held
  key LATER (and a seated one harder to move); in the upgrade gate it would
  pull covered toward 0.5 and move mu.
- **Saved** in the cosave record DISC (seen forms; boosted forms with their
  play seconds since the gain), under the load decisions BIAS follows (a
  reload of the same character keeps memory, dynamic forms from the save; a
  saved dynamic form that no longer exists is dropped at the load),
  written whether or not the bootstrap is usable.
- **Seen in game:** `[Discovery] ... newly gained (inventory|spell)` (debug),
  one `[Discovery] Load: ...` summary per load (info), `new xM sd_w=` on the
  `[Recs]` line, the `[Wildcard]` line's `sd=` (the draw's), `hg theta <id>`
  and `hg status`.
- **Off** (`bDiscoveryBoost = false`): m = 1 and a new item starts no more
  uncertain than any never-picked item; the tracker keeps running, so turning
  it back on boosts nothing old.

**The manager** (`src/learning/WildcardManager.{h,cpp}`) owns, per page, the
cached wildcard, its propensity and its clocks, and nothing else. Its
decisions are `Core::Wildcard::Gate` (`src/core/WildcardGate.h`, host-tested
in `tests/core/WildcardTests.cpp`); the manager adds the clock, the uniforms,
the uid check on the ranked list, the logs and the heartbeat:

- `Plan(page, list)`, before the page's allocation: pin the cached wildcard,
  or -- nothing cached, the refractory over, not in combat, the displayed
  page -- ask for a roll with two uniforms;
- `Commit(page, result, drawnShown)`, after it and after `ApplyLocks` (and
  only for an allocation the pipeline
  keeps: after the page-race check, so an abandoned tick caches, logs and
  counts nothing; `Plan` itself steps the clocks before that check, so an
  abandoned tick that asked for a roll leaves the window open and the next run
  rolls with fresh uniforms -- with page races, about none in play, the logged
  per-window propensity runs a little low): cache a drawn wildcard (info line `[Wildcard] Page P key
  K: 'name' (p=..: roll .. x draw .. of N; rel= sd= w= ..)`) the page shows
  (one the locks hid counts for nothing, above), drop a refused
  one, and spend a roll that drew nothing;
- `UpdateExpiry()`, every tick, across all pages.

**One roll per window.** Once `fRefractorySeconds` have passed since the
page's last wildcard ended, the next run whose seat can take one rolls; a roll
that fails (or comes up with an empty pool) is spent and the refractory
restarts. A run whose seat an override, a hold or a slot lock has never
evaluates the roll, and the next run in the window tries. So P(roll) is the chance per window that
a wildcard appears and the uncertainty term governs how often they do: with
the shipped clocks a page shows one about every 30 + 60 / P(roll) seconds
(150 s at the max, about 6.5 minutes at the base). Before this a failed roll
tried again on the next run, and P(roll) only set a delay of a few runs.

**Per-page cache (v0.19.6, kept).** Each page owns its wildcard and its own
cooldown and refractory clocks, keyed by the page shape (`slotCount`, `seat`):
an INI reload that resizes the page or moves its seat drops the page's
wildcard.

**Per-page flags (R10; the Wheeler leak).** A Wheeler page the player is not
viewing is allocated on the push (`WheelerBackend`) with its OWN cached
wildcard pinned (`WildcardPage::display = false`: it never rolls). Before
R10 it was allocated from the displayed page's ranked list, wildcard swap and
flags included, so the displayed page's wildcard leaked onto the other wheels.

**Persistence and cooldowns:**

- Once drawn, a page's wildcard stays `fCooldownSeconds` (30 s default).
- After it expires (or the seat refuses it, or a roll draws nothing), that
  page waits `fRefractorySeconds` before rolling again (60 s default).
- Combat (0.23.40, unchanged): none placed, every page's dropped at onset, the
  refractory restarted on every page when it ends.
- `UpdateExpiry()` returns `true` if any page's wildcard lapsed, and the caller
  forces a pipeline run.

**Logged:** the v3 log's `wp` on the row shown as the wildcard is
P(roll) x P(the draw shows its form) (two stacks of one form: both shares),
the chance per window that the window shows that form;
the `[Soak]` heartbeat appends `wildcards rolled= relevant= picked=` (relevant:
the row had a positive theta n cap term when drawn; picked: a pick whose chosen
row was shown as the wildcard).

---

## Wheeler Integration

See [6-ui-ux.md](6-ui-ux.md) for the display side. The slot-relevant parts:

- **One managed wheel per page.** `WheelSync` holds a `PageWheel` per page and
  maps a Wheeler wheel index back to a page (`FindPageForWheel`).
- **Urgent auto-focus** is priority-gated by `iAutoFocusMinPriority`
  (default 50), so drowning and the two higher critical-vitals overrides can
  pull focus while a wheel is open, and low-ammo / weapon-charge cannot.
- **Post-activation policy** (`[Wheeler]`) decides what happens to the slot
  after the player activates an entry (`src/wheeler/WheelerClient.cpp:133`):

| Policy | Behaviour |
|--------|-----------|
| **Backfill** (default) | `OnItemUsed` breaks the lock; the slot repopulates on the next pipeline tick, and a cooldown filters the consumed item out |
| **Sticky** | `LockSlotForActivation()` holds the slot for 10 s and the cooldown is skipped, so the activated item stays visible |
| **Empty** | `OnItemUsed` plus `MarkActivationEmptied`; the Wheeler entry is cleared and re-subtexted "Equipped", and a cooldown starts |

- **Feedback.** Every Wheeler activation is a player selection
  (`SelectionTracker::Select`, `EquipSource::Wheeler`, wired in `src/Main.cpp`).
  Once it confirms -- a consumable's count drops, an equip is still worn 3 s
  later -- the pick goes to `ChoiceLearner::OnPick` (through the v3 decision and
  `ChoiceSubscriber`), and to the old learner's choice target for D2. A pick off
  the player's own wheel is noted as player input instead, so the equip that
  follows counts as an outside selection.
- Opening and closing a wheel without acting carries **no penalty** — there is
  no skip-penalty path in the code.

---

## INI Configuration

Shipped template: `configs/Huginn.ini`, copied to
`Data/SKSE/Plugins/Huginn.ini`. Reloaded on save load, or in-game with
`hg reload`.

### [Pages] / [PageN] / [PageN.SlotM]

```ini
[Pages]
iPageCount = 3            ; 1-10 (clamped). Code default 1, shipped INI 3.

[Page0]
sName = Huginn            ; Page display name
iSlotCount = 8            ; 1-10 (clamped). Code default 7 on page 0, 3 elsewhere.

[Page0.Slot0]
sClassification = DamageAny   ; SlotClassification enum name (unknown -> Regular + warning)
bWildcardsEnabled = true      ; May be the page's wildcard key (the last such key in fill order is)
bOverridesEnabled = HP        ; OverrideFilter: None/Any/HP/MP/SP/Other (true/false also accepted)
iPriority = 6                 ; Allocation order (higher = filled first)
bSkipEquipped = true          ; Skip already-equipped candidates (default on)
bRemembrance = true           ; Hold what pressing this slot took off (Remembrance)
```

Every key is optional; a missing `[PageN.SlotM]` section falls back to the
per-slot defaults described under
[Slot Priority System](#slot-priority-system).

### [SlotLocker]

```ini
[SlotLocker]
bKeepSlotPositions = true       ; Keep an item in the slot it was already in (seating)
bHoldSeatedItems = true         ; Hold a seated item until a challenger clears the line
fChallengerConfidence = 0.8     ; P(challenger better) it needs: lead > fChallengerMinGap + z x sigma_Delta (0.24.2)
fChallengerMinGap = 0           ; A minimum lead on top, in score units (0 = confidence alone)
bTestAllChallengers = 0         ; 1 = ask challengers in rank order, first past the line wins (the hold; 0.24.13)
fChallengerMargin = 0.5         ; The fixed margin, only when the ranking carries no beliefs (0.5 = 50%)
bReturnToHomeKey = true         ; A returning item takes back the key it left (home keys)
fHomeKeyMemorySec = 60          ; ...if it left within this long; 0-600, 0 = off
iClassFreeSlots = 3             ; Class cap: items of one slot class on Regular keys at full score (1-10)
fClassRepeatDiscount = 0.5      ; ...and x this for each one past them; 1.0 = off
fRemembranceDurationMs = 15000  ; Remembrance hold length; 0 = off everywhere
fRemembranceMismatchDurationMs = 5000  ; ...on a key whose class it does not fit
sRemembranceTarget = Pressed    ; Pressed | Job (the key whose class fits)
bFillJobKeysFromRegular = false ; A blank job key takes a match off a Regular key
fLockDurationMs = 3000          ; 0 = disable locking
fMinLockDurationMs = 500        ; Minimum time before a lock can break
bLockOnFill = true              ; Lock when a slot fills from empty
bOverridesBreakLock = true      ; Allow high-priority overrides to break locks
iImmediateBreakPriority = 50    ; Override priority that bypasses fMinLockDurationMs
fCombatLockDurationMs = -1      ; In combat: -1 = freeze until combat ends, 0 = fLockDurationMs, else ms (<= 120000)
fCombatNoEnemyReleaseSec = 5    ; ...but combat ends for the lock after this long with no enemy; 0 = off, 0-60
fCombatChallengerMargin = 1.0   ; Combat upsert: the lead over a held key's item it needs; below 0 = off (0.24.29)
fCombatWantedSec = 1.5          ; ...and how long the challenger must have been wanted, s; 0-30
fCombatUpsertCooldownSec = 0    ; At most one combat upsert per key per this long; 0 = no limit
fCombatUpsertSkipSpacingLead = 3.0 ; A lead this wide lands inside the page's 3 s spacing; 0 or <= margin = off (0.24.41)
fPressGraceMs = 600             ; Misclick guard: a key changed this recently acts on its previous item; 0-2000, 0 = off
fVitalBucketHysteresis = 0.03   ; HP/MP/SP level moves up only this far past a boundary (falls at it); 0-0.1
fDistanceBucketHysteresis = 0.1 ; Distance band moves only this fraction past a boundary, both ways; 0-0.5
```

### [Overrides]

```ini
[Overrides]
bEnableCriticalHealth = true
fCriticalHealthThreshold = 0.35   ; Activates below 35%
fCriticalHealthHysteresis = 0.15  ; RELEASE GAP: deactivates at 0.35 + 0.15 = 50%

bEnableCriticalMagicka = true
fCriticalMagickaThreshold = 0.35
fCriticalMagickaHysteresis = 0.15

bEnableCriticalStamina = true
fCriticalStaminaThreshold = 0.35
fCriticalStaminaHysteresis = 0.15

bAllowImpurePotions = true        ; Allow potions with side effects (skooma, etc.)

bHealthSpellFallback = true       ; No potion: offer a self-cast restore spell
bMagickaSpellFallback = true
bStaminaSpellFallback = true

bPinHealthToSlot = true           ; Emergency on its own key (false: mark in place)
bPinMagickaToSlot = true
bPinStaminaToSlot = true

bEnableWeaponCharge = true
fWeaponChargeThreshold = 0.25     ; Must be > 0 (see Override Rules)
fWeaponChargeHysteresis = 0.05

bEnableLowAmmo = true
fLowAmmoThreshold = 10            ; Absolute count, not a percentage
fLowAmmoHysteresis = 15           ; Release gap: deactivates at 25

fMinOverrideDurationMs = 2000     ; Minimum time an override stays active

bEnableDrowning = true            ; Boolean condition, no threshold
```

### [Wildcards]

```ini
[Wildcards]
fBaseProbability = 0.165         ; P(roll) with nothing uncertain near the page
fMaxProbability = 0.5            ; P(roll) with an unknown item at the page's edge
fUniformShare = 0.1              ; the draw's uniform share (every row keeps share/N)
fCooldownSeconds = 30            ; How long a page's wildcard stays once drawn
fRefractorySeconds = 60          ; The window: one roll per window, a failed roll restarts it
```

### [Keybindings] (page cycling)

```ini
[Keybindings]
iPreviousPageKey = 12            ; '-' key (DirectInput scancode)
iNextPageKey = 13                ; '=' key
```

---

## Thread Safety

**SlotSettings** guards `m_pages` with a `std::shared_mutex` and returns copies
from every accessor. A monotonic atomic `m_generation` is bumped on every config
change, so consumers can detect staleness without re-copying.

**SlotAllocator** allocation is a pure function of its inputs apart from
seating: `AllocateSlotsForPage()` takes its inputs and returns a fresh
`SlotAssignments`. Its mutable members are individually guarded:

- `m_currentPage` / `m_pageChanged` — `std::atomic` (input thread writes, update
  thread reads).
- `m_logMutex` — guards the two log-dedup `std::set`s, because allocation runs
  on both the update thread (display page) and a Wheeler callback thread
  (non-current pages).
- `m_cacheMutex` — guards the `shared_ptr` config snapshot. The snapshot is held
  for the duration of a call, so the `SlotConfig` references handed to
  `AllocateSlotsInternal` stay valid across a concurrent INI reload. A reload
  landing between the generation read and the page copy can leave the stored
  generation trailing by one, which only forces a redundant rebuild on the next
  call — it can never serve stale data, because the writer bumps the generation
  only after committing pages.
- `m_seatingMutex` — guards the per-page seating memory (`m_seating`) and the
  generation it was recorded under. Allocation reads a page's row, works on a
  copy, and writes the result back; the lock is never held across the moves.
  The generation compared against is the one `GetConfigSnapshot()` reported for
  the configs this call is using, not a later re-read, so a reload on another
  thread cannot stamp old-layout seats with the new layout's number.

**SlotLocker** guards its per-slot lock array with `std::mutex`; every public
method takes a `lock_guard`. `GetLockSnapshot()` exists so a caller needing
several slots' state (visual-state computation) pays one acquisition instead of
up to three per slot.

**Concurrency model:**
```
Input Thread (- / = keys)
  -> SlotAllocator::SetCurrentPage()   [atomic write + SlotLocker::UnlockAll]

Update Thread (~100ms tick)
  -> OverrideManager::Update() / SlotLocker::Update()   [unconditional]
  -> WildcardManager::Plan()                            [pipeline ticks only, before the allocation]
  -> SlotAllocator::AllocateSlotsForPage()              [seating: mutex-guarded]
  -> SlotLocker::ApplyLocks()                           [mutex-guarded]
  -> WildcardManager::Commit()                          [after the locks: counts a draw only if shown (0.24.6)]
  -> Slot::ComputeVisualStates() -> IntuitionMenu / Wheeler

Wheeler Callback Thread
  -> SlotLocker::OnItemUsed() / LockSlotForActivation() [mutex-guarded]
  -> SlotAllocator::AllocateSlotsForPage()              [non-current pages]
```

---

## See Also

- [0-pipeline.md](0-pipeline.md) - Overall recommendation pipeline
- [1-states.md](1-states.md) - State models for override detection
- [archive/2-classifiers.md](archive/2-classifiers.md) - The old classifiers (archived, 0.24.57)
- [3-candidate-filtering.md](3-candidate-filtering.md) - What reaches the allocator
- [9-implementation-map.md](9-implementation-map.md) - The live learner (ChoiceLearner) and the choice score
- [archive/4-contextual-bandits.md](archive/4-contextual-bandits.md) - The old learner (retired 0.24.57; EquipEventBus, reward signals)
- [6-ui-ux.md](6-ui-ux.md) - Intuition widget and Wheeler display
- [7-dmenu-integration.md](7-dmenu-integration.md) - dMenu-owned settings
- [8-future-work.md](8-future-work.md) - Planned work
- [Console commands](../../CLAUDE.md#console-commands) - `hg page`, `hg unlock`, `hg reload`
