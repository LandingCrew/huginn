"""R8's and R11's 'Done when', mechanically, since the old engine (D2) retired in 0.24.57.

R8 pruned the old ranking layer but kept the old learner for D2's `ln learn mult` feature, and
R11 kept the old classifiers for D2's context rules; this check confined both to the files D2
needed. 0.24.57 retired D2 (the user's call, Release 3 option C): the old learner, its parts,
the context rules, the legacy module and its shadow, the BNDW record, the fallback ranking and
the classifiers' tags are gone. So their names move to PRUNED, and what LEGACY and CLASSIFIER
still allow is only what is live or a test harness, each with its reason.

  PRUNED  symbols that are gone. A whole-word search over the code under src/, tools/ and
          tests/ (comments included; Markdown docs excluded) must find nothing. PRUNED_CPP
          words (the old score's config fields, common words in the Python fit tools) are
          searched in the C++ only. A few common words are pruned only in the files that had
          them (PRUNED_SCOPED). The shipped INI and the dMenu JSON must not carry the pruned
          INI keys (PRUNED_INI_KEYS: every key the old engine read).
          A PRUNED or LEGACY word is also matched in its house spellings: `m_` / `g_` / `s_`
          before it (either case on its first letter: m_featureBanditLearner, s_UsageMemory)
          and a `Get` accessor named for it (GetDominantReason, GetUsageMemoryReader). A bare
          name with its first letter's case flipped (a local `dominantReason`) is not.
  LEGACY  what is left of the old engine's vocabulary, allowed only where listed:
            - the R7 bridge (RankOnUtility, BridgeScore: a slot score stated as a utility,
              ln u), which the slot harness uses (the golden snapshot format's utility tokens,
              the Debug capture harness, the host slot tests and the Debug suite's slot
              tests). Nothing live ranks on a utility. DisplayUtility, its inverse, was deleted
              in 0.24.5 and stays a LEGACY word so a revival fails;
            - patterns allowed nowhere outside the harness, C++ only: the legacy module's facade
              (`Legacy::`, `Scoring::Legacy`, `#include "learning/legacy/...`, `ctx.legacy`,
              `legacy.<member>`), a member read of the old utility or its parts (`.utility`,
              `.breakdown`, `.contextWeight`, `.learningScore`, ...; `Col::utility`, the
              effect column, is not one), the v3 row's copy of it (`.util`), the old floors'
              keep flag (`.Scored()`, `::Scored`), a member read of the v3 row's OldScore
              columns or the OldRun head (`.old.<member>`), and any name with `legacyShadow` /
              `legacy_shadow` in it (the D2 shadow). Each is how the old engine would come back
              without its old names;
            - a few words in one file only (FILE_PATTERNS): a bare `utility` / `breakdown` in
              ScoredCandidate.h's code, `Suppress` in PipelineCoordinator.cpp (the
              favorite_suppressed filter's input, read once), and any `.old` read on the live
              learner's path (ChoiceLearner.cpp, ChoiceSubscriber.h, core/ChoiceUpdate.h).
          A file that ranks or does slot math live (ScoredCandidate.h, SlotScoreMath.h,
          PipelineCoordinator.cpp) is never allowed whole: it is a patterned budget (BUDGET), a
          fixed number of lines each in its exact form, so a new use fails on the count and a
          changed one on the pattern.
  STALE   phrases that describe a pruned behaviour as live, in code and comments, two lines at
          a time.
  REQUIRED code that must stay, verbatim up to whitespace: the bootstrap reads the old engine's
          row features as retired (`util missing` the row constant, the rest dropped), the
          embedded bootstrap stands in for a missing or invalid file, an old save's BNDW record
          is skipped; and R11's facet readers.
  CLASSIFIER what survives of the old spell / item / scroll classifiers: their classes, which
          since 0.24.57 read only live fields (a spell's school, cost, range and concentration
          flag; an item's form kind and magnitude; a scroll's school, magnitude and cost), and
          ItemType (the item's form kind: the candidate source and the soul gem split). They may
          appear only in the classifiers' own files, the candidate types that copy them, the
          Debug registry widget, or a budgeted file in its exact form. CODE ONLY: comments are
          stripped first. The tag and type vocabulary they once produced (SpellTag, ItemTag,
          WeaponTag, ScrollType, ElementType, ...) is PRUNED; a member read of a candidate's
          `.tags` / `.tagsExt` / `.element`, the spell type enum and the registries' views by
          type or tag stay CLASSIFIER patterns, allowed nowhere live. The live engine (slot
          classes, filters, overrides, label, display) reads the effect catalog's facets
          (core/CapFacets.h).

What the check is: a guard against ACCIDENTAL reintroduction, by name and by plain member read.
It does not try to defeat a deliberate evasion (a structured binding, a macro, a new accessor
written outside ScoredCandidate.h to hide a read).

Exits 1 and prints every hit on a violation; 0 otherwise. Standard library only.

usage:  python -I tools/prune/r8_check.py [--verbose]
        (--verbose also lists the allowlisted LEGACY and CLASSIFIER hits per file)
        python -I tools/prune/test_r8_check.py   (the mutation probes: each must FAIL the check)
"""
import argparse
import fnmatch
import re
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
EXCLUDE = ['tools/prune/*']   # this script and its probes name every symbol on purpose

# Code files only: comments count, Markdown does not.
CODE_GLOBS = ['*.h', '*.hpp', '*.cpp', '*.inl', '*.py', '*.as']
CPP_GLOBS = ['*.h', '*.hpp', '*.cpp', '*.inl']
ROOTS = ['src', 'tools', 'tests']
CPP_ROOTS = ['src', 'tests']

# ---------------------------------------------------------------------------------------------
# PRUNED: must appear nowhere in code (map Phase 6 item 6 as R8.4 built it, plus what R8.1 and
# R8.3 pruned that has a name of its own).
# ---------------------------------------------------------------------------------------------
PRUNED = {
    # Favourites rank scaling (the uniform fFavoritesBoostMax multiplier stays in the floors)
    'ApplyFavoritesRankScaling': 'favourites rank scaling',
    'fFavoritesBoostMin': 'favourites rank scaling: INI key',
    'favoritesBoostMin': 'favourites rank scaling: config field',
    'FAVORITES_BOOST_MIN': 'favourites rank scaling: default',
    'm_favoriteRankScratch': 'favourites rank scaling: scratch',
    # The potion tier preference
    'ApplyPotionTierPreference': 'potion tier preference',
    'PotionTierPreference': 'potion tier preference: enum',
    'potionTierPreference': 'potion tier preference: config field',
    'ParsePotionTierPreference': 'potion tier preference: parser',
    'sPotionTierPreference': 'potion tier preference: INI key',
    'POTION_TIER_PREFERENCE': 'potion tier preference: default',
    'POTION_TIER_STEP': 'potion tier preference: the 1.5 step (ScorerConfig.h:28)',
    # The old weights' reason and its attribution
    'DominantReason': 'the dominant context reason',
    'DominantContextReason': 'the dominant context reason: UtilityScorer forward',
    'ReasonAppliesTo': 'the per-slot reason attribution (ExplanationLabel.h:108)',
    'ContextReasonAttribution': 'ContextReasonAttribution.{h,cpp}',
    'ContextRuleEngine_Reason': 'ContextRuleEngine_Reason.cpp',
    'ContextReasonSignals': 'the label-only signals only DominantReason read',
    'WeightFieldFor': 'the reason -> weight field table',
    'ReasonWeightField': 'the reason -> weight field table: type',
    # The skip gate's old inputs (R8.3 replaced them with the need signature)
    'ambientSignature': 'the skip gate ambient signature',
    'm_lastAmbientSignature': 'the skip gate ambient signature: latch',
    'IsElementalWindowActive': 'the skip gate elemental window',
    'm_elementalWindowActive': 'the skip gate elemental window: flag',
    'elementalDamageActive': 'the skip gate elemental window: context field',
    'm_wasElementalDamageActive': 'the skip gate elemental window: latch',
    # The potion multiplier's own combat timer (R8.1: it reads the combat_onset clock)
    'OnCombatStart': 'the potion multiplier\'s own combat timer (and UtilityScorer\'s pass-through)',
    'OnCombatEnd': 'the potion multiplier\'s own combat timer (and UtilityScorer\'s pass-through)',
    'ConsumeCombatTransition': 'the StateManager latch that fed that timer',
    # Dead accessors and helpers off the D2 path (R8.4 review)
    'GetFeatureBanditLearner': 'Globals accessor with no caller (slipped past -w FeatureBanditLearner)',
    'GetUsageMemory': 'Globals accessor with no caller',
    'GetContextWeight': 'ScoredCandidate::GetContextWeight, no caller',
    # tools/replay's old learner (map Phase 4)
    'ChoiceTarget': 'tools/replay old learner policy',
    'UsefulLife': 'tools/replay old learner policy',
    'pseudo_confidence': 'tools/replay old learner helper',
    # R11 (map Phase 10): the per-type dumps, gone with the classifiers they printed
    # (`hg dump all` is the one load-order dump, from the effect catalog)
    'Cmd_DumpSpells': 'R11: hg dump spells', 'Cmd_DumpFood': 'R11: hg dump food',
    'Cmd_DumpPotions': 'R11: hg dump potions', 'Cmd_DumpScrolls': 'R11: hg dump scrolls',
    'Cmd_DumpWeapons': 'R11: hg dump weapons', 'Cmd_DumpApparel': 'R11: hg dump apparel',
    'Cmd_DumpDiseases': 'R11: hg dump diseases', 'ItemSubclass': 'R11: the potion dump\'s classifier subclass',
    'RetryDecidedType': 'R11: SpellClassifier\'s dump-only probe',
    # R11: live readers of the classifiers, replaced by the effect catalog's facets
    'GetBestPotion': 'R11: ItemRegistry\'s potion pick by classifier type (OverrideManager::BestRestorePotion)',
    'IsResistPotionRedundant': 'R11: the resist filter by classifier tags (CandidateFilters::IsResistRedundant)',
    'IsResistSpellRedundant': 'R11: the resist filter by classifier type and element',
    'MatchesSpell': 'R11: SlotClassifier\'s tag arms (core/CapFacets.h Matches)',
    'MatchesItem': 'R11: SlotClassifier\'s tag arms', 'MatchesScroll': 'R11: SlotClassifier\'s tag arms',
    'MatchesWeapon': 'R11: SlotClassifier\'s tag arms',
    # R11 (the verifier's round): the classifier readers the override finders still reached
    'HasHarmfulSideEffects': 'R11: ItemData\'s side-effect test by tags (core/CapFacets.h HasSideEffect)',
    'GetBestCurePoisonPotion': 'R11: ItemRegistry\'s cure pick by tag (OverrideManager::FindCurePoisonItem)',
    'GetBestWaterbreathingPotion': 'R11: ItemRegistry\'s waterbreathing pick by tag (FindWaterbreathingItem)',
    'BestPotionPick': 'R11: ItemRegistry\'s pick struct (OverrideManager\'s own PotionPick)',
    # 0.24.57: the old engine (D2) retired (Release 3, option C). Its learner and parts:
    'FeatureBanditLearner': '0.24.57: the old learner', 'g_featureBanditLearner': '0.24.57: the old learner: global',
    'FeatureItemMetrics': '0.24.57: the old learner: per-item metrics',
    'ItemLearningData': '0.24.57: the old learner: per-item state',
    'StateFeatures': '0.24.57: the old learner: its 18-float press-time features',
    'BanditSubscriber': '0.24.57: the old learner\'s equip-bus subscriber',
    'UsageMemorySubscriber': '0.24.57: recency\'s equip-bus subscriber', 'EquipSubscribers': '0.24.57: their header',
    'PendingNegative': '0.24.57: the old learner\'s passed-over picks',
    'UsageMemory': '0.24.57: the old learner: recency', 'g_usageMemory': '0.24.57: recency: global',
    'UsageEvent': '0.24.57: recency: its event',
    'PriorCalculator': '0.24.57: the old score: prior', 'CorrelationBooster': '0.24.57: the old score: correlations',
    'PotionDiscriminator': '0.24.57: the old score: potion multiplier',
    # the old utility, its floors and the cold start
    'ComputeAdaptiveLambda': '0.24.57: the old utility', 'ComputeUtility': '0.24.57: the old utility',
    'ScoreCandidateInternal': '0.24.57: the old utility', 'ExplainCandidate': '0.24.57: the old utility',
    'LegacyPass': '0.24.57: the legacy pass', 'FloorPass': '0.24.57: the old floors',
    'FloorParams': '0.24.57: the old floors: parameters', 'PassResult': '0.24.57: the old floors: result',
    'minimumUtility': '0.24.57: an old floor', 'minimumContextWeight': '0.24.57: an old floor',
    'coldStartUCBBoost': '0.24.57: the cold start', 'isColdStartBoosted': '0.24.57: the cold start: flag',
    'fMinimumUtility': '0.24.57: INI key', 'fMinimumContextWeight': '0.24.57: INI key',
    'fColdStartUCBBoost': '0.24.57: INI key',
    # the context rules (the floors' input) and their weights
    'ContextRuleEngine': '0.24.57: the context rules', 'EvaluateRules': '0.24.57: the context rules',
    'ContextWeightMap': '0.24.57: the context rules\' output', 'WeightForCandidate': '0.24.57: the old context weight',
    'IsHardContextGated': '0.24.57: the old context gate', 'ContextWeightForCandidate': '0.24.57: its file',
    'ContextWeightConfig': '0.24.57: [ContextWeights] config', 'ContextWeightSettings': '0.24.57: [ContextWeights] loader',
    'SetContextWeightConfig': '0.24.57: [ContextWeights] config setter',
    'DefaultContextWeightConfig': '0.24.57: [ContextWeights] defaults',
    # the legacy module, its facade and the D2 feature
    'LegacyScorer': '0.24.57: the legacy scorer', 'g_legacyScorer': '0.24.57: the legacy scorer: global',
    'LegacyLearnFeature': '0.24.57: the D2 feature', 'LegacyRun': '0.24.57: the legacy module\'s run',
    'LegacyFeature': '0.24.57: the D2 feature in the score', 'SetLegacy': '0.24.57: the D2 feature in the score',
    'FallbackRanking': '0.24.57: the ranking without a bootstrap (the embedded bootstrap replaces it)',
    'KeptFor': '0.24.57: the legacy facade', 'KeptCount': '0.24.57: the legacy facade',
    'RowFor': '0.24.57: the legacy facade', 'OldScoreCapture': '0.24.57: the legacy facade',
    'LearnerCounts': '0.24.57: the legacy facade', 'RecsFloors': '0.24.57: the [Recs] lm note\'s floors flag',
    'legacyScored': '0.24.57: the old floors\' keep flag', 'legacyLive': '0.24.57: the switch in the run',
    'lnLearnMult': '0.24.57: the D2 feature\'s value', 'utilMissing': '0.24.57: the D2 feature\'s floors flag',
    'ShadowEnabled': '0.24.57: the shadow switch', 'SetShadowEnabled': '0.24.57: the shadow switch',
    'bLegacyLearnFeature': '0.24.57: the D2 switch (INI key)', 'bShadowLegacy': '0.24.57: the shadow switch (INI key)',
    # the old utility's row features (format v1): read as retired since 0.24.57 (core/Bootstrap.cpp)
    'ln_util': '0.24.57: a retired row feature', 'ln_learn_mult': '0.24.57: a retired row feature',
    'util_missing': '0.24.57: a retired row feature (its weight is Model::rowConst)',
    'ln_fav': '0.24.57: a retired row feature', 'ln_corr': '0.24.57: a retired row feature',
    'ln_potion': '0.24.57: a retired row feature', 'ln_learner': '0.24.57: a retired row feature',
    # the D2 shadow (0.24.17)
    'LegacyShadowPass': '0.24.57: the D2 shadow\'s pass', 'ShadowCompare': '0.24.57: the D2 shadow\'s ranks and tally',
    'ShadowLegacyPages': '0.24.57: the D2 shadow\'s pages', 'ShadowLegacyMu': '0.24.57: the D2 shadow\'s mu',
    'RanksAndPages': '0.24.57: the D2 shadow pass', 'TallyShadowPick': '0.24.57: the [Soak] shadow tally',
    'RecordShadowPick': '0.24.57: the [Soak] shadow tally', 'statelessBOrder': '0.24.57: B\'s stateless page',
    'AllocateStateless': '0.24.57: the shadow\'s stateless pages (core/SlotAllocStateless.h keeps the rest)',
    # the BNDW record, the v3 OldScore columns, the v2 selection log's D2 parts
    'BanditSerializer': '0.24.57: the BNDW record', 'LoadedBanditData': '0.24.57: the BNDW record',
    'BndwHeader': '0.24.57: the BNDW record', 'SaveBanditRecord': '0.24.57: the BNDW record',
    'ApplyPendingBanditData': '0.24.57: the BNDW record', 'kRecordType_BanditWeights': '0.24.57: the BNDW record '
                                                          '(kRecordType_RetiredBanditWeights: the load skips it)',
    'OldScore': '0.24.57: the v3 OldScore columns', 'OldRun': '0.24.57: the v3 OldRun head',
    'wouldUtil': '0.24.57: an OldScore column',
    'OldLearnerUpdate': '0.24.57: the old learner on the learning clock', 'OldLearnerClear': '0.24.57: same',
    # the console and the Debug suites
    'Cmd_Weights': '0.24.57: hg weights', 'Cmd_DumpWeights': '0.24.57: hg dump weights',
    'Huginn_Weights': '0.24.57: hg dump weights\' file',
    'RunFeatureBanditLearnerTests': '0.24.57: a D2 Debug suite', 'RunStateFeaturesTests': '0.24.57: a D2 Debug suite',
    'RunMultiplicativeScoringTests': '0.24.57: a D2 Debug suite', 'RunRegressionTests': '0.24.57: a D2 Debug suite',
    'RunCosaveTests': '0.24.57: the BNDW Debug suite', 'RunBuffElementResistTest': '0.24.57: a D2 Debug suite',
    'RunOverrideNamespaceTests': '0.24.57: the Huginn_Overrides.ini section parser\'s Debug suite',
    # the classifiers' tags and types (R11 confined them to D2's inputs; they went with it)
    'SpellTag': '0.24.57: a classifier tag', 'SpellTagExt': '0.24.57: a classifier tag',
    'ItemTag': '0.24.57: a classifier tag', 'ItemTagExt': '0.24.57: a classifier tag',
    'WeaponTag': '0.24.57: a classifier tag', 'ScrollTag': '0.24.57: a classifier tag',
    'ScrollTagExt': '0.24.57: a classifier tag', 'HasTag': '0.24.57: a classifier tag test',
    'HasTagExt': '0.24.57: a classifier tag test', 'ScrollType': '0.24.57: a classifier type',
    'ElementType': '0.24.57: a classifier type', 'SpellTypeToString': '0.24.57: a classifier type',
    'ElementTypeToString': '0.24.57: a classifier type', 'TypeEvidenceToString': '0.24.57: a classifier type',
    'CombatSkill': '0.24.57: the item classifier\'s skill enum', 'UtilitySkill': '0.24.57: same',
    'PopulateItemTags': '0.24.57: the item classifier\'s tags', 'DeriveItemTypeFromTags': '0.24.57: same',
    'DetermineSpellTags': '0.24.57: the spell classifier\'s tags', 'DetermineSpellType': '0.24.57: same',
    'DetermineElementType': '0.24.57: same', 'DetermineWeaponTags': '0.24.57: the weapon classifier\'s tags',
    'DetermineAmmoTags': '0.24.57: same',
    'GetItemsByType': '0.24.57: a registry view by classifier type', 'GetSpellCountByType': '0.24.57: same',
    'GetSoulGemsByCapacity': '0.24.57: a registry view by classifier tag',
    'SpellOverrides': '0.24.57: Huginn_Overrides.ini (type / tag corrections)', 'SpellOverride': '0.24.57: same',
    'ItemOverrides': '0.24.57: Huginn_Overrides.ini', 'ItemOverride': '0.24.57: same',
    'ReportOverrideUsage': '0.24.57: Huginn_Overrides.ini', 'Huginn_Overrides': '0.24.57: the file itself',
    'MatchOverrideSection': '0.24.57: the Huginn_Overrides.ini section parser (IniLoad.h)',
    'OverrideDomain': '0.24.57: same', 'OverrideSectionMatch': '0.24.57: same',
}
# The old score's config fields (ScorerConfig.h until 0.24.57): C++ only, they are common words in
# the Python fit tools.
PRUNED_CPP = {
    'lambdaMin': '0.24.57: an old score field', 'lambdaMax': '0.24.57: an old score field',
    'explorationWeight': '0.24.57: an old score field', 'favoritesBoostMax': '0.24.57: an old score field',
    'FavoritesMultiplier': '0.24.57: an old score part', 'topNCandidates': '0.24.57: an old score field',
    'bowArrowBonus': '0.24.57: an old score field', 'crossbowBoltBonus': '0.24.57: an old score field',
    'meleeDefensiveBonus': '0.24.57: an old score field', 'silverUndeadBonus': '0.24.57: an old score field',
    'fortifySchoolBonus': '0.24.57: an old score field', 'staffLowMagickaBonus': '0.24.57: an old score field',
    'twoHandedDefensiveBonus': '0.24.57: an old score field', 'combatStartWindow': '0.24.57: an old score field',
    'regenPotionCombatStartMult': '0.24.57: an old score field',
    'flatRestoreLowResourceMult': '0.24.57: an old score field',
}
# Words too common to search repo-wide: pruned only in the files that had them.
PRUNED_SCOPED = [
    ('Learner', 'tools/replay/*.py', 'tools/replay old learner (class Learner)'),
    ('Current', 'tools/replay/*.py', 'tools/replay old learner policy (class Current)'),
    # R8.1: the scorer's two Suppress skips became the favorite_suppressed filter. The live
    # scorer must not test the mode again. FavoritesMode::Suppress itself stays: the INI's mode,
    # the filter's input, and the legacy scorer's fav = 0 arm, which keeps the v3 OldScore
    # columns of a filter drop as they were.
    ('Suppress', 'src/learning/UtilityScorer.*', 'the scorer\'s Suppress branches (now a filter)'),
    # 0.24.17 (review round 1): the untagged names engine A's values once had in the pipeline,
    # before the pure pass (core/LegacyShadowPass.h) took them; a revival would carry A's values
    # past the legacyShadow tag.
    ('shadowExtras', 'src/pipeline/PipelineCoordinator.*', '0.24.17: A\'s extras now live in the pure pass'),
    ('shadowFeat', 'src/pipeline/PipelineCoordinator.*', '0.24.17: A\'s features are legacyShadowFeat'),
    ('scoresA', 'src/pipeline/PipelineCoordinator.*', '0.24.17: A\'s page scores now live in the pure pass'),
    ('scoresANow', 'src/pipeline/PipelineCoordinator.*', '0.24.17: A\'s page scores now live in the pure pass'),
    # 0.24.17 (review round 2): the allocation input the pass leaves holding A's order and mu, under
    # its old untagged names (it is legacyShadowAllocInput, legacyShadowInput, legacyShadowPageInput)
    ('allocInput', 'src/pipeline/PipelineCoordinator.*', '0.24.17: the shadow\'s input is legacyShadowAllocInput'),
    ('shadowInput', 'src/pipeline/PipelineCoordinator.*', '0.24.17: it is legacyShadowInput'),
    ('pageInput', 'src/pipeline/PipelineCoordinator.*', '0.24.17: it is legacyShadowPageInput'),
]
# Every INI key the old engine read: R8's two, and 0.24.57's (the old score's [Scoring] keys, the
# switches, fFavoritesBoostMax, [ContextWeights] but fDarkLightLevel, which moved to [Candidates]).
# The section header [ContextWeights] too.
PRUNED_INI_KEYS = [
    'sPotionTierPreference', 'fFavoritesBoostMin', 'fFavoritesBoostMax', 'bLegacyLearnFeature',
    'bShadowLegacy', 'fBowArrowBonus', 'fColdStartUCBBoost', 'fCombatStartWindow',
    'fCrossbowBoltBonus', 'fExplorationWeight', 'fFlatRestoreLowResourceMult', 'fFortifySchoolBonus',
    'fLambdaMax', 'fLambdaMin', 'fMeleeDefensiveBonus', 'fMinimumContextWeight', 'fMinimumUtility',
    'fRegenPotionCombatStartMult', 'fSilverUndeadBonus', 'fStaffLowMagickaBonus',
    'fTwoHandedDefensiveBonus', 'iTopNCandidates', 'bAlcoholSatisfiesHunger',
    'fHealthSmoothingExponent', 'fMagickaSmoothingExponent', 'fStaminaSmoothingExponent',
    'fWeaponChargeSmoothingExponent', 'fWeightAllyInjured', 'fWeightAtAlchemyLab',
    'fWeightAtEnchanter', 'fWeightAtForge', 'fWeightBuffCombat', 'fWeightBuffPotion', 'fWeightCold',
    'fWeightDarkness', 'fWeightDiseased', 'fWeightEnemyCasting', 'fWeightFallingHigh', 'fWeightFrozen',
    'fWeightHungry', 'fWeightInCombat', 'fWeightLookingAtLock', 'fWeightMultipleEnemies',
    'fWeightNeedsAmmo', 'fWeightNoWeapon', 'fWeightOnFire', 'fWeightPoisoned', 'fWeightShocked',
    'fWeightSneaking', 'fWeightSoulGem', 'fWeightSpell', 'fWeightSummon', 'fWeightTargetDaedra',
    'fWeightTargetDragon', 'fWeightTargetUndead', 'fWeightUnderwater', 'fWeightWeapon',
    'ContextWeights',
]
# Phrases that describe a pruned behaviour as live (comments included): (name, regex, why).
STALE = [
    # Present tense only ("is derived / comes from"): the history notes that say what R8.3 and
    # R8.4 replaced ("the reason derived off the weight map ... is gone") stay.
    ('reason from weights', r'\breason\b[^.;]{0,80}?\b(?:is|are)\s+(?:derived|computed|taken)\b[^.;]{0,80}?'
                            r'\bfrom\s+the\s+(?:scorer\'?s\s+|old\s+)?context\s+weights?\b'
                            r'|\breason\b[^.;]{0,40}?\bcomes\s+from\s+the\s+(?:scorer\'?s\s+|old\s+)?context\s+weights?\b',
     'the display reason came from the old context weights (DominantReason); since R8.3 it comes '
     'from the page\'s explanations (PipelineCoordinator::UpdateContextReason)'),
    # Present tense only: the notes that say what a dump found on a date stay.
    ('per-type dump as live', r'`?hg dump (?:spells|food|potions|scrolls|weapons|apparel|diseases)`?\s+'
                              r'(?:classifies|walks|prints|writes|lists|is\s+the)\b',
     'R11 deleted the per-type dumps; `hg dump all` is the one load-order dump'),
]
# Code that must stay (path, regex over the whole file, why): deleting it lets the old engine back
# in without naming anything new. Whitespace-tolerant.
# 0.24.57: the old engine's row features are read as retired, the embedded bootstrap stands in for
# a missing file (no fallback ranking), an old save's BNDW record is skipped.
REQUIRED = [
    ('src/core/Bootstrap.cpp',
     r'if \(name == Choice::kUtilMissingName\) \{\s*m\.rowConst = w;\s*\+\+rep\.featuresWeighted;\s*continue;\s*\}\s*'
     r'if \(std::find\(Choice::kRetiredFeatureNames\.begin\(\), Choice::kRetiredFeatureNames\.end\(\), name\) !=\s*'
     r'Choice::kRetiredFeatureNames\.end\(\)\) \{\s*if \(w != 0\.0\) \+\+rep\.featuresRetired;\s*continue;\s*\}',
     '0.24.57: the bootstrap reads the old engine\'s row features as retired: `util missing`\'s weight is the '
     'row constant every mu carries, a weight on any other (R6\'s D2 weighs `ln learn mult`) is dropped'),
    ('src/core/ChoiceScore.h',
     r'kRetiredFeatureNames\{\s*"ln util", "util missing", "ln learn mult", "ln fav", "ln corr", "ln potion", '
     r'"ln learner",\s*\};',
     '0.24.57: every row feature of the old engine is on the retired list (a name off it would be read as a '
     'live feature, or refused)'),
    ('src/core/ChoiceScore.h', r'FeatureTerm\(const Model& m, const Features& f\) noexcept\s*\{\s*double s = m\.rowConst;',
     '0.24.57: mu carries the row constant first, as the sum did when `util missing` (1 on every row) was its '
     'first weighted feature: bit-identical to engine B (tests/core/EngineBPinTests.cpp)'),
    ('src/learning/ChoiceLearner.cpp', r'if \(!fileRead\) text\.assign\(Shipped::BootstrapText\(\)\);',
     '0.24.57: a missing or invalid bootstrap file reads the copy compiled into the DLL (the fallback ranking '
     'that stood in for it retired with the old engine)'),
    ('src/persist/CosaveCallbacks.cpp',
     r'case kRecordType_RetiredBanditWeights:\s*(?://[^\n]*\n\s*)*logger::info\([^;]*\);\s*break;',
     '0.24.57: an old save\'s BNDW record is skipped with one info line, never read'),
]
# R11: the facets' readers stay wired (a deleted call would let the classifiers back by default).
REQUIRED += [
    ('src/slot/SlotClassifier.cpp', r'return\s+Core::Facets::Matches\(\s*SubjectOf\(candidate\),\s*classification\);',
     'R11: SlotClassifier answers from core/CapFacets.h over the effect catalog'),
    ('src/slot/SlotClassifier.cpp', r'return\s+Core::Facets::Classify\(\s*SubjectOf\(candidate\)\);',
     'R11: the class (class cap, v2 log, dump) from core/CapFacets.h'),
    ('src/candidate/CandidateFilters.cpp', r'subject = Effect::SubjectOf\(candidate\);\s*\}\s*const auto f = subject\.facets;',
     'R11: the filters read the candidate\'s facets (0.24.21: in the arms that read them)'),
    ('src/override/OverrideManager.cpp', r'Effect::FacetsOfForm\(sd\.formID\)\.facets\.Has\(restore\)',
     'R11: the restore-spell fallback reads the restore facet'),
    ('src/override/OverrideManager.cpp', r'return\s+Core::Facets::HasSideEffect\(ff\.facets\);',
     'R11: the override finders\' pure-before-impure split reads the self_harm / intoxication / hostile facets'),
    ('src/override/OverrideManager.cpp',
     r'const float restored = PotionRestoreWithin\(item\.data\.formID, target\.av, target\.vital, windowSec\);',
     'R11: a restore potion ranks on its restore row, not the costliest effect\'s magnitude'),
    ('src/candidate/CandidateFilters.cpp', r'if \(!Core::Facets::ResistJudgeable\(facets\)\) return false;',
     'R11: a hostile or damaging spell (an elemental cloak\'s resist rider) is never resist-filtered'),
    ('src/pipeline/PipelineCoordinator.cpp',
     r'sc\.subject = filterSubjects\[sc\.runRow\];\s*\}\s*else \{\s*sc\.subject = Effect::SubjectOf\(sc\.candidate\);\s*\}\s*'
     r'sc\.hasSubject = true;',
     'R11: every ranked row carries its facets for the slot code (0.24.21: the filters\' lookup when it found one)'),
]
# Searched for those keys by name: a missing one is a violation (a move would hide a key).
REQUIRED_INI = ['configs/Huginn.ini', 'Data/SKSE/Plugins/dmenu/customSettings/Huginn.json']

# ---------------------------------------------------------------------------------------------
# LEGACY: what is left of the old engine's vocabulary (0.24.57: the R7 bridge), allowed only in
# the slot harness; the patterns below are allowed nowhere else.
# ---------------------------------------------------------------------------------------------
LEGACY = [
    # the utility -> rank-score bridge (ln u): only the slot harness states scores as utilities
    'RankOnUtility', 'BridgeScore', 'DisplayUtility',
]
# Patterns, C++ only: the old engine coming back without its old names (see the docstring).
LEGACY_CPP_PATTERNS = {
    'Legacy::': r'\bLegacy::|\bScoring::Legacy\b',
    'legacy include': r'#\s*include\s+"learning/legacy/',
    'ctx.legacy': r'\bctx\.legacy\b',
    'legacy.<member>': r'\blegacy\.(?:ran|rows|rowOf|kept|weights|Skip|Clear|ResolveRows)\b',
    # `.`, `->` and `::` (a qualified name, e.g. a pointer to member); `Col::utility` is the
    # effect column enum (core/EffectColumns.h), not the old utility. The slot harness's
    # CandidateRec::utility (the golden snapshot's utility token) is read only in its files.
    '.utility': r'(?:\.|->|(?<!\bCol)::)\s*utility\b',
    '.breakdown': r'(?:\.|->|::)\s*breakdown\b',
    # the v3 row's copy of the old utility (DecisionLog::Row::util, gone in v4)
    '.util': r'(?:\.|->)\s*util\b',
    # the old floors' keep test (Legacy::Row::Scored) and the v3 row's flag for it (Flag::Scored,
    # gone in v4), under any qualifier
    '.Scored()': r'(?:\.|->)\s*Scored\s*\(',
    '::Scored': r'::\s*Scored\b',
    # the v3 row's OldScore columns and the decision's OldRun head, read through a member
    '.old.<member>': r'(?:\.|->)\s*old\s*(?:\.|->)',
    # the D2 engine in shadow (0.24.17): no left boundary, a prefixed name carries A's values too
    'legacy shadow': r'(?i:legacy_?shadow)\w*',
    'breakdown part': r'(?:\.|->|::)\s*(?:contextWeight|rewardEstimate|learningScore|recencyBoost|correlationBonus'
                      r'|potionMultiplier|favoritesMultiplier|ToCompactString|ToDetailString)\b',
}

# Patterns that make a LEGACY line in one file only: words too common to tag everywhere.
FILE_PATTERNS = {
    # Inside ScoredCandidate a bare `utility` (or `breakdown`) is the old utility back: a field,
    # an accessor or a comparator on it. Code only (before any `//`): the comments name it.
    'src/learning/ScoredCandidate.h': {
        'bare utility': r'^(?:(?!//).)*\b(?:utility|breakdown)\b',
    },
    # R8.1 made the scorer's Suppress skips the favorite_suppressed filter. The pipeline reads
    # FavoritesMode::Suppress once, for that filter's input (HardGateInputs); a second read
    # would be a skip put back.
    'src/pipeline/PipelineCoordinator.cpp': {
        'Suppress': r'\bSuppress\b',
    },
}
# The live learner's path (the rows it trains on: RowFeatures, OnPick, ChoiceSet): any read of a
# row's or a decision's `.old`, an alias included (`const auto& o = r.old;`). Not repo-wide:
# `.old` is a common member name (MiniRegex's backtrack entries).
for _p in ('src/learning/ChoiceLearner.cpp', 'src/learning/ChoiceSubscriber.h', 'src/core/ChoiceUpdate.h'):
    FILE_PATTERNS.setdefault(_p, {})['.old'] = r'(?:\.|->)\s*old\b'

ALLOW = [
    # The R7 slot math states slot scores as utilities through the bridge: the golden snapshot
    # format (utility tokens), the Debug capture harness and the host slot tests. The bridge's
    # definition (core/SlotScoreMath.h) and ScoredCandidate.h hold live ranking code (RanksBefore,
    # operator<, SlotScore()), so they are patterned budgets below, not whole-file allows.
    ('src/core/SlotSnapshotIO.*', 'the R7 golden snapshot format: utility tokens bridged on load'),
    ('src/slot/SlotCapture.cpp', 'the R7 capture harness (Debug, test mode): synthetic scores as utilities'),
    ('tests/core/SlotScoreMathTests.cpp', 'the bridge\'s host test'),
    ('tests/core/SlotAlloc*', 'host slot tests: synthetic scores as utilities'),
    ('tests/core/LegacySlotPolicy.h', 'host slot tests: the R7 slot policy that orders by utility'),
]

# Files allowed a fixed number of LEGACY lines. With patterns, EVERY LEGACY line in the file
# must match one of them: the exact form each kept use takes. A new use anywhere in the file
# fails on the count, a changed one on the pattern. Shrinking is fine, growing needs this table
# edited, with a reason. Comment lines count against the budget like code. A budget of 0 names
# a live file that must stay clean, for the message.
BUDGET = {
    # The favorite_suppressed filter's input: the one read of FavoritesMode::Suppress (with its
    # comment line).
    'src/pipeline/PipelineCoordinator.cpp': (2, [
        r'^\s*// favourites mode \(Suppress favourites are left out\)\.$',
        r'^\s*g_utilityScorer->GetConfig\(\)\.favoritesMode == Scoring::FavoritesMode::Suppress\);$',
    ], 'the favorite_suppressed filter\'s input (HardGateInputs)'),
    # The bridge on a candidate, for the slot harness (SlotCapture, the Debug suite's slot tests).
    'src/learning/ScoredCandidate.h': (2, [
        r'^\s*void RankOnUtility\(float u\) noexcept \{$',
        r'^\s*score = Core::BridgeScore\(u\);$',
    ], 'RankOnUtility, the bridge for the slot harness (nothing live ranks on a utility)'),
    'src/core/SlotScoreMath.h': (1, [
        r'^\s*\[\[nodiscard\]\] inline SlotScore BridgeScore\(float utility\) noexcept$',
    ], 'the bridge: the BridgeScore definition'),
    # The in-game Debug suite's slot tests state their synthetic scores as utilities.
    'src/Tests.cpp': (15, [r'\bRankOnUtility\(', r'\bBridgeScore\('],
                      'the Debug suite\'s slot tests: synthetic scores as utilities through the bridge'),
    'src/learning/UtilityScorer.h': (0, None, 'the live scorer: no old engine'),
    'src/learning/UtilityScorer.cpp': (0, None, 'the live scorer: no old engine'),
    'src/learning/ChoiceSubscriber.h': (0, None, 'the live learner\'s subscriber: no old engine'),
    'src/learning/ChoiceLearner.cpp': (0, None, 'the live learner: no old engine'),
    'src/learning/SelectionLogV3.cpp': (0, None, 'the rows the live learner trains on: no old engine (v4)'),
}

# ---------------------------------------------------------------------------------------------
# CLASSIFIER (R11; 0.24.57): what survives of the old classifiers, confined to their own files.
# ---------------------------------------------------------------------------------------------
CLASSIFIER = [
    # The classifiers: since 0.24.57 they read only live fields (a spell's school, cost, range and
    # concentration flag; an item's form kind and magnitude; a scroll's school, magnitude and cost),
    # which the registries, the candidates and the Debug views carry. The tags they also produced
    # are PRUNED.
    'SpellClassifier', 'ItemClassifier', 'ScrollClassifier', 'ClassifySpell', 'ClassifyItem', 'ClassifyScroll',
    'ClassifySoulGem',
    # ItemType: the item's form kind (potion, poison, food, soul gem, ...), which routes an item to its
    # candidate source and splits soul gems off; the effect catalog's facets answer what it does.
    'ItemType', 'ItemTypeToString',
]
# C++ patterns (code only): the spell type enum (not the game's RE::MagicSystem::SpellType), and a
# member read of a candidate's or a registry entry's tag fields, all gone since 0.24.57 and allowed
# nowhere live. `.element` is not looked for in src/core (the effect mapper's own `raw.element`;
# core cannot see the candidate types).
CLASSIFIER_CPP_PATTERNS = {
    'SpellType': r'(?<!MagicSystem::)(?<![A-Za-z0-9_])SpellType(?![A-Za-z0-9_])',
    '.tags': r'(?:\.|->)\s*(?:tags|tagsExt)\b',
    '.element': r'(?:\.|->)\s*element\b',
    # The registries' and ItemData's old views by classifier type or tag (0.24.57: deleted): a call
    # from a live file would read the classifiers through an allowlisted file's member function (how
    # the override finders kept reading tags through ItemData::HasHarmfulSideEffects).
    'potion views': r'\bGet(?:Best)?(?:Health|Magicka|Stamina|Resist(?:Fire|Frost|Shock|Poison|Magic)|'
                    r'Cure(?:Disease|Poison)|Fortify(?:School|Combat|Utility)|Invisibility|Waterbreathing)'
                    r'Potions?(?:ByMagnitude)?\b|\bGetItemsWithTag\b|\bIsFortify(?:Destruction|Smithing)\b',
    # ScrollRegistry's old views by ScrollType or element (0.24.57: deleted).
    'scroll views': r'\bGet(?:Best)?(?:Damage|Healing|Defensive|Utility|Summon|Fire|Frost|Shock)Scrolls?\b'
                    r'|\bGetScrollsByType\b',
}
CLASSIFIER_ALLOW = [
    ('src/spell/*', 'the spell classifier and registry (school, cost, range, concentration)'),
    ('src/learning/item/*', 'the item classifier and registry (ItemType: the form kind; magnitude)'),
    ('src/scroll/*', 'the scroll classifier and registry (school, magnitude, cost)'),
    ('src/weapon/*', 'the weapon classifier and registry (its type, charge and enchantment)'),
    ('src/candidate/CandidateTypes.*', 'the candidates\' copies of those fields (an item candidate\'s ItemType)'),
    ('src/ui/RegistryDebugWidget.cpp', 'the Debug registry widget: shows the registries\' fields, places nothing'),
]
# Files allowed a fixed number of CLASSIFIER lines (code only), each in one of its exact forms.
CLASSIFIER_BUDGET = {
    # The soul gem split: the registry's own form-kind decision (TESSoulGem, or a mod's soul-gem
    # alchemy item), which routes gems to their own candidate path; not an effect judgement.
    'src/candidate/CandidateGenerator.cpp': (2, [
        r'^\s*if \(invItem\.data\.type == Item::ItemType::SoulGem\) \{$',
        r'^\s*if \(item\.data\.type != Item::ItemType::SoulGem\) return;$',
    ], 'the soul gem split (the registry\'s form kind)'),
    # The in-game Debug suite: the item classifier's own test (RunItemClassifierTests: the form
    # kind of the load order's potions), the item registry's health-potion test and the synthetic
    # items the slot tests build with a form kind. Counted (0.24.57: 179 -> 29, the tag tests and
    # the tag-stated synthetic candidates gone).
    'src/Tests.cpp': (29, None, 'the Debug suite: the item classifier\'s test and synthetic items\' form kind'),
}

def strip_comments(text):
    """C++ text without // and /* */ comments (line count kept; string literals not parsed)."""
    out = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), text, flags=re.S)
    return '\n'.join(re.sub(r'//.*$', '', ln) for ln in out.split('\n'))


def classifier_allowed(path):
    for pat, why in CLASSIFIER_ALLOW:
        if fnmatch.fnmatch(path, pat):
            return why
    return None


def check_classifier(tree, out, verbose=False):
    """R11: (violations, paths, allowed counts)."""
    rx_words = word_rx(CLASSIFIER)
    rx_pats = [(name, re.compile(p)) for name, p in CLASSIFIER_CPP_PATTERNS.items()]
    per_file = defaultdict(list)
    for path, text in tree.items():
        cpp = matches(path, CPP_ROOTS, CPP_GLOBS)
        code = strip_comments(text) if cpp else re.sub(r'#.*$', '', text, flags=re.M)
        for i, line in enumerate(code.splitlines(), 1):
            tags = [m.group(0) for m in rx_words.finditer(line)]
            if cpp:
                for name, prx in rx_pats:
                    if name == '.element' and path.startswith('src/core/'):
                        continue
                    if prx.search(line):
                        tags.append(name)
            if tags:
                per_file[path].append((path, i, sorted(set(tags)), line))
    violations, allowed_counts = [], {}
    for path, fh in sorted(per_file.items()):
        why = classifier_allowed(path)
        if why:
            allowed_counts[path] = (len(fh), why)
            continue
        if path in CLASSIFIER_BUDGET:
            n, pats, why = CLASSIFIER_BUDGET[path]
            cps = [re.compile(p) for p in pats] if pats else None
            off = [h for h in fh if cps is not None and not any(c.search(h[3]) for c in cps)]
            if len(fh) <= n and not off:
                allowed_counts[path] = (len(fh), f'budget {n}{", patterned" if cps else ""}; {why}')
                continue
            if len(fh) > n:
                out(f'CLASSIFIER budget: {path} has {len(fh)} line(s), budget {n} ({why}); all listed below')
                violations += fh
            else:
                out(f'CLASSIFIER budget: {path}: {len(off)} line(s) match none of its allowed forms ({why})')
                violations += off
            continue
        violations += fh
    if violations:
        out(f'CLASSIFIER: {len(violations)} hit(s) of the classifiers outside their files:')
        for path, i, tags, line in violations:
            out(f'  {path}:{i}: [{", ".join(tags)}] {line.strip()[:160]}')
    else:
        out(f'CLASSIFIER: 0 hits outside the allowlist ({len(CLASSIFIER)} symbols and {len(CLASSIFIER_CPP_PATTERNS)} '
            f'patterns, code only; {sum(c for c, _ in allowed_counts.values())} allowed lines in '
            f'{len(allowed_counts)} files, {len(CLASSIFIER_BUDGET)} budgeted)')
    if verbose:
        for path, (n, why) in sorted(allowed_counts.items()):
            out(f'  {n:4d}  {path}  ({why})')
    return violations, sorted({v[0] for v in violations})


# ---------------------------------------------------------------------------------------------
# The scan: over a {path: text} map, so the probes (test_r8_check.py) can mutate it in memory.
# ---------------------------------------------------------------------------------------------
def word_rx(words, prefixed=False):
    """Whole-word match. prefixed: a PRUNED / LEGACY word in its house spellings too -- `m_` / `g_` /
    `s_` before it (either case on its first letter) and a `Get` accessor named for it, with or
    without a camel suffix (GetUsageMemoryReader). A word that already carries a prefix
    (g_usageMemory) matches as itself only. One alternation per prefix, so a line without one
    costs one character test more than the plain match."""
    alt = '|'.join(re.escape(w) for w in words)
    free = [w for w in words if w[:1].isalpha() and not re.match(r'[mgs]_', w)] if prefixed else []
    if free:
        cased = sorted({c + w[1:] for w in free for c in (w[0].lower(), w[0].upper())})
        caps = sorted({w[0].upper() + w[1:] for w in free})
        alt = (f'(?:{alt})|[mgs]_(?:{"|".join(re.escape(w) for w in cased)})'
               f'|Get(?:{"|".join(re.escape(w) for w in caps)})(?:[A-Z0-9]\\w*)?')
    return re.compile(r'(?<![A-Za-z0-9_])(?:' + alt + r')(?![A-Za-z0-9_])')


def matches(path, roots, globs):
    return any(path.startswith(r + '/') for r in roots) and any(fnmatch.fnmatch(path, g) for g in globs)


def load_tree():
    """Every code file under ROOTS, tracked or untracked-not-ignored (so it works before a commit)."""
    res = subprocess.run(['git', 'ls-files', '-co', '--exclude-standard', '--', *ROOTS], cwd=REPO,
                         capture_output=True, text=True, encoding='utf-8', errors='replace')
    if res.returncode != 0:
        sys.exit(f'git ls-files failed: {res.stderr.strip()}')
    tree = {}
    for path in sorted(set(res.stdout.splitlines())):
        if '__pycache__' in path or any(fnmatch.fnmatch(path, e) for e in EXCLUDE):
            continue
        if not matches(path, ROOTS, CODE_GLOBS):
            continue
        p = REPO / path
        if p.is_file():
            tree[path] = p.read_text(encoding='utf-8', errors='replace')
    return tree


def load_ini():
    """The shipped INI, its templates and the dMenu JSON (None: missing)."""
    # The shipped INI and the dMenu JSON by name, so a move or rename fails the check; the
    # templates and the other INIs by glob.
    files = sorted({p.relative_to(REPO).as_posix() for p in (REPO / 'configs').rglob('*.ini')}
                   | set(REQUIRED_INI))
    out = {}
    for f in files:
        p = REPO / f
        out[f] = p.read_text(encoding='utf-8', errors='replace') if p.exists() else None
    return out


def allowed(path):
    for pat, why in ALLOW:
        if fnmatch.fnmatch(path, pat):
            return why
    return None


def check(tree, ini, verbose=False, out=print):
    """Returns (number of violations, the paths that had them)."""
    bad = 0
    bad_paths = []

    # --- PRUNED ---
    rx = word_rx(list(PRUNED), prefixed=True)
    rx_cpp = word_rx(list(PRUNED_CPP), prefixed=True)
    hits = []
    for path, text in tree.items():
        cpp = matches(path, CPP_ROOTS, CPP_GLOBS)
        scoped = [w for w, g, _ in PRUNED_SCOPED if fnmatch.fnmatch(path, g)]
        rx_s = word_rx(scoped, prefixed=True) if scoped else None
        for i, line in enumerate(text.splitlines(), 1):
            words = [m.group(0) for m in rx.finditer(line)]
            if cpp:
                words += [m.group(0) for m in rx_cpp.finditer(line)]
            if rx_s:
                words += [m.group(0) for m in rx_s.finditer(line)]
            if words:
                hits.append((path, i, sorted(set(words)), line))
    if hits:
        out(f'PRUNED: {len(hits)} hit(s) of removed symbols:')
        for path, i, words, line in sorted(hits):
            out(f'  {path}:{i}: [{", ".join(words)}] {line.strip()[:160]}')
        bad += len(hits)
        bad_paths += [h[0] for h in hits]
    else:
        out(f'PRUNED: 0 hits ({len(PRUNED) + len(PRUNED_CPP) + len(PRUNED_SCOPED)} symbols: {len(PRUNED)} over '
            f'{", ".join(ROOTS)}, {len(PRUNED_CPP)} over the C++, {len(PRUNED_SCOPED)} scoped to their files; '
            f'code and comments)')

    ini_hits = []
    ini_rx = re.compile(r'\b(' + '|'.join(re.escape(k) for k in PRUNED_INI_KEYS) + r')\b')
    for f, text in ini.items():
        if text is None:
            # A moved or renamed file would let a pruned key back in unseen: a violation.
            out(f'PRUNED INI keys: missing {f} (the check cannot read it)')
            bad += 1
            bad_paths.append(f)
            continue
        for i, line in enumerate(text.splitlines(), 1):
            for m in ini_rx.finditer(line):
                ini_hits.append((f, i, m.group(1), line.strip()))
    if ini_hits:
        out(f'PRUNED INI keys: {len(ini_hits)} hit(s):')
        for f, i, k, line in ini_hits:
            out(f'  {f}:{i}: [{k}] {line[:160]}')
        bad += len(ini_hits)
        bad_paths += [h[0] for h in ini_hits]
    else:
        out(f'PRUNED INI keys: 0 hits ({len(PRUNED_INI_KEYS)} keys in {len(ini)} files: '
            f'configs/**/*.ini and the dMenu JSON)')

    # --- STALE: comments that describe a pruned behaviour (two lines at a time, so a sentence
    # wrapped over a line break is still seen) ---
    stale = []
    stale_rx = [(name, re.compile(p, re.IGNORECASE), why) for name, p, why in STALE]
    for path, text in tree.items():
        lines = text.splitlines()
        seen = set()
        for i in range(len(lines)):
            pair = lines[i] + ' ' + re.sub(r'^\s*(?://+|#+|\*+)?\s*', '', lines[i + 1]) if i + 1 < len(lines) \
                else lines[i]
            for name, prx, why in stale_rx:
                if prx.search(pair) and (name, i) not in seen and (name, i - 1) not in seen:
                    seen.add((name, i))
                    stale.append((path, i + 1, name, why, lines[i]))
    if stale:
        out(f'STALE: {len(stale)} comment(s) describe a pruned behaviour:')
        for path, i, name, why, line in stale:
            out(f'  {path}:{i}: [{name}: {why}] {line.strip()[:160]}')
        bad += len(stale)
        bad_paths += [s[0] for s in stale]
    else:
        out(f'STALE: 0 hits ({len(STALE)} phrase(s))')

    # --- REQUIRED ---
    missing = [(p, why) for p, rx_req, why in REQUIRED
               if p not in tree or not re.search(rx_req, tree[p])]
    if missing:
        out(f'REQUIRED: {len(missing)} piece(s) of code gone:')
        for p, why in missing:
            out(f'  {p}: {why}')
        bad += len(missing)
        bad_paths += [p for p, _ in missing]
    else:
        out(f'REQUIRED: all {len(REQUIRED)} present')

    # --- LEGACY ---
    rx_words = word_rx(LEGACY, prefixed=True)
    rx_pats = [(name, re.compile(p)) for name, p in LEGACY_CPP_PATTERNS.items()]
    per_file = defaultdict(list)
    for path, text in tree.items():
        cpp = matches(path, CPP_ROOTS, CPP_GLOBS)
        file_pats = [(name, re.compile(p)) for name, p in FILE_PATTERNS.get(path, {}).items()]
        for i, line in enumerate(text.splitlines(), 1):
            tags = [m.group(0) for m in rx_words.finditer(line)]
            if cpp:
                tags += [name for name, prx in rx_pats if prx.search(line)]
            tags += [name for name, prx in file_pats if prx.search(line)]
            if tags:
                per_file[path].append((path, i, sorted(set(tags)), line))
    violations = []
    allowed_counts = {}
    for path, fh in sorted(per_file.items()):
        why = allowed(path)
        if why:
            allowed_counts[path] = (len(fh), why)
            continue
        if path in BUDGET:
            n, pats, why = BUDGET[path]
            cps = [re.compile(p) for p in pats] if pats else None
            off = [h for h in fh if cps is not None and not any(c.search(h[3]) for c in cps)]
            if len(fh) <= n and not off:
                allowed_counts[path] = (len(fh), f'budget {n}{", patterned" if cps else ""}; {why}')
                continue
            if len(fh) > n:
                out(f'LEGACY budget: {path} has {len(fh)} LEGACY line(s), budget {n} ({why}); all listed below')
                violations += fh
            else:
                out(f'LEGACY budget: {path}: {len(off)} line(s) match none of its allowed forms ({why})')
                violations += off
            continue
        violations += fh
    for path, (n, _, why) in BUDGET.items():   # a budgeted file with no LEGACY line at all
        if path not in per_file:
            allowed_counts[path] = (0, f'budget {n}; {why}')
    if violations:
        out(f'LEGACY: {len(violations)} hit(s) outside the slot harness:')
        for path, i, tags, line in violations:
            out(f'  {path}:{i}: [{", ".join(tags)}] {line.strip()[:160]}')
        bad += len(violations)
        bad_paths += [v[0] for v in violations]
    else:
        out(f'LEGACY: 0 hits outside the allowlist ({len(LEGACY)} symbols and '
            f'{len(LEGACY_CPP_PATTERNS)} patterns; {sum(c for c, _ in allowed_counts.values())} allowed lines '
            f'in {len(allowed_counts)} files, {len(BUDGET)} of them budgeted)')
    if verbose:
        for path, (n, why) in sorted(allowed_counts.items()):
            out(f'  {n:4d}  {path}  ({why})')

    # --- CLASSIFIER (R11) ---
    cv, cpaths = check_classifier(tree, out, verbose)
    bad += len(cv)
    bad_paths += cpaths
    return bad, sorted(set(bad_paths))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--verbose', action='store_true')
    args = ap.parse_args()
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8', errors='replace')   # code comments carry arrows and dashes
    bad, _ = check(load_tree(), load_ini(), args.verbose)
    print('r8_check: FAIL' if bad else 'r8_check: PASS')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
