"""Mutation probes for r8_check.py (R8.4): each one plants a way back for the pruned ranking
layer, in memory, and the check must FAIL on the file it planted it in. The unmutated tree must
PASS. Standard library only.

usage:  python -I tools/prune/test_r8_check.py

A probe is (name, path, anchor, line, mode): `line` goes after (mode 'after') the first line
containing `anchor`, or replaces that line (mode 'replace'); 'delete-next' drops the line after
the anchor and 'delete-block' the anchor's line through its closing brace. The probes cover the verifier's
dodges of the first version of the check (utility ranking again through a member read, the
facade names, a changed allowed form) and the earlier set (old-engine names in the live scorer,
the pipeline, the console, the Debug suite, the display). 0.24.57: the old engine retired, so
the probes plant it where the live engine ranks, logs and learns, and the new ones check what keeps
it out: the retired row features, the row constant, the embedded bootstrap, the BNDW skip, the
removed names in allowed files and the removed INI keys.
"""
import io
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import r8_check as rc  # noqa: E402

PC = 'src/pipeline/PipelineCoordinator.cpp'
US = 'src/learning/UtilityScorer.cpp'
IM = 'src/ui/IntuitionMenu.cpp'
SC = 'src/learning/ScoredCandidate.h'
SC_LESS = 'return Core::RanksBefore(score, TieBreakDps(), other.score, other.TieBreakDps());'
SC_SLOT = 'return isRememberedOnly ? Core::kUnrankedScore : score;'
SL = 'src/slot/SlotLocker.cpp'
CL = 'src/learning/ChoiceLearner.cpp'
# after RowFeatures' last line
CL_END = 'if (r.flags & DL::Flag::Eligible) f[static_cast<std::size_t>(C::Feature::eligible)] = 1.0;'
CU = 'src/core/ChoiceUpdate.h'
CU_EQ = 'if (r.flags & F::Equipped) continue;'
V3 = 'src/learning/SelectionLogV3.cpp'
V3_MU = 'r.mu = e.shadowMu;'
SM = 'src/telemetry/SoakMetrics.cpp'
SM_INC = '#include "learning/ChoiceLearner.h"'
BS = 'src/core/Bootstrap.cpp'
CS = 'src/core/ChoiceScore.h'
CC = 'src/persist/CosaveCallbacks.cpp'
# RankOnChoice's per-row line, its scoring call, and the pipeline's call of it
PC_RANK = 'x.feat[static_cast<size_t>(C::Feature::eligible)] = 1.0;'
PC_SCORE = 'C::ScoreForRanking(model, tick, attrs, extras, gateRows'
PC_CALL = 'ctx.scoredCandidates = RankOnChoice(ctx, candidates);'

# 0.24.57: the old engine retired. The probes that planted a way back for it into the code that
# carried it (the legacy pass, the D2 switch, the shadow's pass) now plant it where the live
# engine ranks, logs and learns; the probes of D2's own wiring went with it.
PROBES = [
    ('0.24.57: util missing weighted as a live feature again (REQUIRED)', BS, 'm.rowConst = w;',
     '                m.w[0] = w;', 'replace'),
    ("0.24.57: a retired feature's weight kept (REQUIRED: its continue deleted)", BS, 'if (w != 0.0) ++rep.featuresRetired;',
     '', 'delete-next'),
    ('0.24.57: ln learn mult off the retired list (REQUIRED)', CS, '"ln util", "util missing", "ln learn mult"',
     '        "ln util", "util missing", "ln fav", "ln corr", "ln potion", "ln learner",', 'replace'),
    ('0.24.57: mu without the row constant (REQUIRED)', CS, 'double s = m.rowConst;',
     '        double s = 0.0;', 'replace'),
    ('0.24.57: a missing bootstrap no longer reads the embedded copy (REQUIRED)', CL, 'if (!fileRead) text.assign(Shipped::BootstrapText());',
     '', 'replace'),
    ("0.24.57: an old save's BNDW read again (REQUIRED)", CC, 'BNDW (the retired old learner',
     '            ReadRetiredBandit(a_intfc, version, length);', 'replace'),
    ('0.24.57: the BNDW serializer back', CC, '#include "Globals.h"',
     '#include "persist/BanditSerializer.h"', 'after'),
    ('0.24.57: the old learner back in the Debug suite', 'src/Tests.cpp', 'namespace',
     'static void RunFeatureBanditLearnerTests();', 'after'),
    ('0.24.57: hg weights back', 'src/console/ConsoleCommands.cpp', 'namespace Huginn::Console',
     '   static void Cmd_Weights(std::string_view);', 'after'),
    ('0.24.57: the D2 switch read from the INI', 'src/settings/SettingsReloader.cpp', '#include "SettingsReloader.h"',
     'static constexpr auto kKey = "bLegacyLearnFeature";', 'after'),
    ('0.24.57: an old score field read in the live scorer (PRUNED_CPP)', US, 'namespace Huginn::Scoring',
     '    static float s_probe = DefaultScorerConfig().explorationWeight;', 'after'),
    ('0.24.57: the context rules back', SL, '#include',
     '#include "context/ContextRuleEngine.h"', 'after'),
    ('0.24.57: a v3 OldScore column back in the log', V3, V3_MU,
     '            r.old.wouldUtil = 0.0f;', 'after'),
    ('0.24.57: a third bridge line in ScoredCandidate.h (budget)', SC, SC_SLOT,
     '            return isRememberedOnly ? Core::kUnrankedScore : Core::BridgeScore(1.0f);', 'replace'),
    ('0.24.57: a sixteenth bridge line in the Debug suite (budget)', 'src/Tests.cpp', 'sc.RankOnUtility(10.0f - static_cast<float>(i));',
     '            sc.RankOnUtility(1.0f);', 'after'),
    ('0.24.57: a classifier tag back in an allowed file (PRUNED)', 'src/learning/item/ItemData.h', '#pragma once',
     'enum class ItemTag : uint64_t {};', 'after'),
    ('0.24.57: the corrections file loaded again (PRUNED)', 'src/spell/SpellRegistry.cpp', '#include "Config.h"',
     'static constexpr auto kOverrides = "Data/SKSE/Plugins/Huginn_Overrides.ini";', 'after'),
    ('0.24.57: the item form kind read in the label (CLASSIFIER)', 'src/display/ExplanationLabel.h', 'return "Ally Support";',
     '            if (std::get<Candidate::ItemCandidate>(candidate).type == Item::ItemType::Poison) return "x";', 'after'),
    ('0.24.57: a weapon tag read in the overrides (CLASSIFIER)', 'src/override/OverrideManager.cpp', '#include "effect/Facets.h"',
     'static bool W(const Candidate::WeaponCandidate& w) { return w.tags != 0; }', 'after'),
    ("0.24.20: A's page key as a member in the slot locker", SL, '#include',
     'static int m_legacyShadowKeyA = -2;', 'after'),
    ('0.24.20: a shadow name with a word before it', SL, '#include',
     'static bool haveLegacyShadow = false;', 'after'),
    ('0.24.20: a snake_case shadow name', SL, '#include',
     'static int legacy_shadow_rank_a = 0;', 'after'),
    ('0.24.20: the switch as a global', SL, '#include',
     'static bool g_legacyLive = false;', 'after'),
    ("0.24.20: the floors' keep flag as a member", SL, '#include',
     'static bool m_legacyScored = false;', 'after'),
    ('0.24.20: the old learner as a member (first letter lowered)', SL, '#include',
     'static void* m_featureBanditLearner = nullptr;', 'after'),
    ('0.24.20: recency as a static', SL, '#include',
     'static int s_UsageMemory = 0;', 'after'),
    ('0.24.20: a Get accessor for recency with a suffix', SL, '#include',
     'int GetUsageMemoryReader();', 'after'),
    ('0.24.20: the dominant reason back as a Get accessor (PRUNED)', SL, '#include',
     'int GetDominantReason();', 'after'),
    ('0.24.20: the skip gate ambient signature back as a member (PRUNED)', SL, '#include',
     'static int m_ambientSignature = 0;', 'after'),
    ('0.24.20: an old floor as a static in the live scorer', US, 'namespace Huginn::Scoring',
     '    static float s_minimumUtility = 0.0f;', 'after'),
    ('0.24.20: the learner reads the v3 Scored flag', CL, CL_END,
     '            if (r.flags & DL::Flag::Scored) f[static_cast<std::size_t>(C::Feature::eligible)] += 1.0;', 'after'),
    ('0.24.20: the learner reads the old floor', CL, CL_END,
     '            if (r.old.floor == 0) f[0] += 1.0;', 'after'),
    ('0.24.20: lm from the old would-be utility in the learner', CL, CL_END,
     '            if (std::isfinite(r.old.wouldUtil)) f[static_cast<std::size_t>(C::Feature::ln_learn_mult)] = std::log(r.old.wouldUtil);', 'after'),
    ('0.24.20: an alias of the OldScore columns in the learner', CL, CL_END,
     '            const auto& probeOld = r.old;', 'after'),
    ('0.24.20: the training set drops rows the floors cut (aliased flag)', CU, CU_EQ,
     '                if (!(r.flags & F::Scored)) continue;', 'after'),
    ('0.24.20: the training set reads the old floor', CU, CU_EQ,
     '                if (r.old.floor != 0) continue;', 'after'),
    ('0.24.20: the subscriber skips picks the old floors kept nothing for', 'src/learning/ChoiceSubscriber.h', 'if (event.v3Decision) Feed(m_learner, *event.v3Decision);',
     '            if (event.v3Decision && event.v3Decision->ctx && event.v3Decision->ctx->old.scored == 0) return;', 'after'),
    ("0.24.20: the slot locker reads an eligible row's old floor", SL, '#include',
     'static int Probe(const Huginn::Learning::PipelineStateCache::EligibleRow& e) { return e.old.floor; }', 'after'),
    ('0.24.20: a second Scored flag read in the v3 log', V3, V3_MU,
     '            if (r.flags & Flag::Scored) r.mu = 0.0;', 'after'),
    ("0.24.17: A's mu ranks the live list in RankOnChoice", PC, PC_SCORE,
     '    for (size_t i = 0; i < rows; ++i) scores[i] = ctx.legacyShadow.mu[i];', 'after'),
    ("0.24.17: the live allocation ranks on A's mu", PC, PC_CALL,
     '    for (auto& sc : ctx.scoredCandidates) sc.score = ctx.legacyShadow.mu[sc.runRow];', 'after'),
    ("0.24.17: the live scores from A's mu in ShadowLegacyPages", PC, 'sc.hasSubject = true;',
     '        sc.score = ctx.legacyShadow.mu[sc.runRow];', 'after'),
    ("0.24.17: the live page driven by A's page key", PC, 'sc.hasSubject = true;',
     '        if (!ctx.legacyShadow.keyA.empty() && ctx.legacyShadow.keyA[0] >= 0) ctx.assignments.clear();', 'after'),
    ("0.24.17: A's scores written into the ranked list after the pass", PC, PC_CALL,
     '        ctx.scoredCandidates[0].score = ctx.legacyShadow.mu[0];', 'after'),
    ('0.24.17: B made A (the live feature with the switch literal true)', PC, PC_RANK,
     '        C::SetLegacy(x.feat, C::LegacyFeature(true, lg.Scored(), static_cast<double>(lg.lnLearnMult)));', 'after'),
    ("0.24.17: A's feature into the live extras", PC, PC_RANK,
     '        if (shadowA) C::SetLegacy(x.feat, legacyShadowFeat[i]);', 'after'),
    ("0.24.17: the live pass scores on A's features", PC, PC_SCORE,
     '    for (size_t i = 0; i < legacyShadowFeat.size(); ++i) C::SetLegacy(extras[i].feat, legacyShadowFeat[i]); C::ScoreForRanking(model, tick, attrs, extras, gateRows, atLimit ? outIdx : SIZE_MAX, leftOut, rows, scores);', 'replace'),
    ("0.24.17: the live pass on a revived untagged A extras (the verifier's; PRUNED_SCOPED)", PC, PC_SCORE,
     '    C::ScoreForRanking(model, tick, attrs, shadowExtras, gateRows, atLimit ? outIdx : SIZE_MAX, leftOut, rows, scores);', 'replace'),
    ("0.24.17: a copy of A's feature vector", PC, PC_RANK,
     '        auto probeCopy = legacyShadowFeat;', 'after'),
    ("0.24.17: the learner reads A's page key", CL, CL_END,
     '            if (r.legacyShadowKeyA >= 0) f[static_cast<std::size_t>(C::Feature::eligible)] += 1.0;', 'after'),
    ("0.24.17: the learner reads B's stateless page key", CL, CL_END,
     '            if (r.legacyShadowKeyB0 >= 0) f[0] += 1.0;', 'after'),
    ("0.24.17: the learner reads B's shadow rank", CL, CL_END,
     '            if (r.legacyShadowRankB > 0) f[0] += 1.0;', 'after'),
    ('0.24.17: the learner reads util again', CL, CL_END,
     '            const bool scored = std::isfinite(r.util);', 'after'),
    ("0.24.17: the live learner's subscriber reads A's mu", 'src/learning/ChoiceSubscriber.h', 'if (event.v3Decision) Feed(m_learner, *event.v3Decision);',
     '            if (event.v3Decision && event.v3Decision->ctx && !event.v3Decision->ctx->rows.empty() && event.v3Decision->ctx->rows[0].legacyShadowMu > 0.0f) return;', 'after'),
    ("0.24.17: the slot locker reads A's page key", SL, '#include',
     'static int Probe(const Huginn::Learning::PipelineStateCache::EligibleRow& e) { return e.legacyShadowKeyA; }', 'after'),
    ('0.24.17: a display backend reads the shadow run', 'src/display/WheelerBackend.cpp', '#include',
     'static bool Probe(const Huginn::Pipeline::PipelineContext& c) { return c.legacyShadow.ran; }', 'after'),
    ("0.24.17: the [Soak] tally's read of A's key used elsewhere in the log", V3, V3_MU,
     '            if (e.legacyShadowKeyA >= 0) r.flags |= Flag::Shown;', 'after'),
    ('0.24.17: an A score from the allocation input into the live list (old name; PRUNED_SCOPED)', PC, PC_CALL,
     '    if (!ctx.allocInput.candidates.empty()) ctx.scoredCandidates.front().score = ctx.allocInput.candidates.front().score;', 'after'),
    ('0.24.17: an A score from the allocation input into the live list', PC, PC_CALL,
     '    if (!ctx.legacyShadowAllocInput.candidates.empty()) ctx.scoredCandidates.front().score = ctx.legacyShadowAllocInput.candidates.front().score;', 'after'),
    ('0.24.17: the allocation input read in DeriveDisplayLabels', PC, 'void PipelineCoordinator::DeriveDisplayLabels(PipelineContext& ctx)',
     '{ const double aTop = ctx.legacyShadowAllocInput.candidates.empty() ? 0.0 : ctx.legacyShadowAllocInput.candidates[0].score; (void)aTop; }', 'after'),
    ('0.24.17: the page-input alias read after the pass (old name; PRUNED_SCOPED)', PC, PC_CALL,
     '    if (pageInput && !pageInput->candidates.empty()) ctx.scoredCandidates.front().score = pageInput->candidates[0].score;', 'after'),
    ('0.24.17: the D2 switch set in the pipeline', PC, PC_CALL,
     '    ctx.legacyLive = true;', 'after'),
    ('0.24.17: the D2 switch back in the run context', 'src/pipeline/PipelineCoordinator.h', '#pragma once',
     'inline bool legacyLive = false;', 'after'),
    ('0.24.17: the D2 feature value back on a ranked row', PC, PC_RANK,
     '        x.feat[0] = static_cast<double>(lg.lnLearnMult);', 'after'),
    ('0.24.17: the [Soak] tally read for a live decision', SM, SM_INC,
     'static int s_probe = legacyShadowWindowTally.keysOnA;', 'after'),
    ("0.24.17: B reads A's feature from the legacy row", PC, PC_RANK,
     '        x.feat[static_cast<size_t>(C::Feature::ln_learn_mult)] = 1.0;', 'after'),
    ("0.24.17: the D2 floors flag added to B's mu", PC, PC_RANK,
     '        x.bMu += 0.1 * static_cast<double>(sc.utilMissing);', 'after'),
    ("0.24.17: the old floor filters B's rows", PC, PC_RANK,
     '        if (sc.old.floor != 0) x.covered = 1.0;', 'after'),
    ('R11: a tag read back in SlotClassifier', 'src/slot/SlotClassifier.cpp', 'namespace Huginn::Slot',
     '    static bool Probe(const Candidate::SpellCandidate& s) { return Spell::HasTag(s.tags, Spell::SpellTag::RestoreHealth); }', 'after'),
    ('R11: the summon filter by classifier type', 'src/candidate/CandidateFilters.cpp', 'if (f.Has(F::Summon) &&',
     '                    if (c.type == Spell::SpellType::Summon &&', 'replace'),
    ('R11: a potion styled by classifier type', 'src/slot/SlotUtils.h', 'if (subject.kind == Core::Effect::Kind::Potion) {',
     '                    if (item.type == Item::ItemType::HealthPotion) {', 'replace'),
    ('R11: a classifier include in the console', 'src/console/ConsoleCommands.cpp', '#include "effect/Facets.h"',
     '#include "learning/item/ItemClassifier.h"', 'after'),
    ('R11: a per-type dump back', 'src/console/ConsoleCommands.cpp', 'namespace Huginn::Console',
     '   static void Cmd_DumpSpells(std::string_view);', 'after'),
    ('R11: a tagsExt read in the label', 'src/display/ExplanationLabel.h', 'return "Ally Support";',
     '            if (std::get<Candidate::SpellCandidate>(candidate).tagsExt != Spell::SpellTagExt{}) return "x";', 'after'),
    ('R11: an element read in the filters', 'src/candidate/CandidateFilters.cpp', 'const bool isFood = subject.kind == Core::Effect::Kind::Food;',
     '        const auto probeElement = std::get<SpellCandidate>(candidate).element;', 'after'),
    ('R11: SlotClassifier no longer asks the facets (REQUIRED)', 'src/slot/SlotClassifier.cpp', 'return Core::Facets::Matches(SubjectOf(candidate), classification);',
     '        return false;', 'replace'),
    ('R11: the filters no longer read the facets (REQUIRED)', 'src/candidate/CandidateFilters.cpp', 'subject = Effect::SubjectOf(candidate);',
     '            subject = Core::Facets::Subject{};', 'replace'),
    ('R11: a third soul gem line (budget)', 'src/candidate/CandidateGenerator.cpp', 'if (item.data.type != Item::ItemType::SoulGem) return;',
     '            if (item.data.type == Item::ItemType::HealthPotion) return;', 'after'),
    ('R11: the potion pick by type back', 'src/override/OverrideManager.cpp', '#include "effect/Facets.h"',
     '// const auto pick = registry->GetBestPotion(type, 1.0f);', 'after'),
    ('R11: a classifier type read in the pipeline', PC, 'sc.hasSubject = true;',
     '        if (sc.Is<Candidate::ItemCandidate>() && sc.As<Candidate::ItemCandidate>().type == Item::ItemType::Poison) continue;', 'after'),
    ('R11: a classifier header in a display backend', 'src/display/IntuitionBackend.cpp', '#include',
     '#include "spell/SpellClassifier.h"', 'after'),
    ('R11: the tag side-effect test back in the overrides', 'src/override/OverrideManager.cpp', '#include "effect/Facets.h"',
     '// if (!i.data.HasHarmfulSideEffects()) pure = &i;', 'after'),
    ('R11: a registry potion view by tag called from the overrides', 'src/override/OverrideManager.cpp', '#include "effect/Facets.h"',
     'static const auto* P(const Item::ItemRegistry& r) { return r.GetBestResistFirePotion(); }', 'after'),
    ('R11: the overrides stop asking the side-effect facets (REQUIRED)', 'src/override/OverrideManager.cpp', 'return Core::Facets::HasSideEffect(ff.facets);',
     '        return false;', 'replace'),
    ('R11: the cloak guard dropped from the resist filter (REQUIRED)', 'src/candidate/CandidateFilters.cpp', 'if (!Core::Facets::ResistJudgeable(facets)) return false;',
     '', 'replace'),
    ('R11: a restore potion ranked by the costliest effect again (REQUIRED)', 'src/override/OverrideManager.cpp', 'const float restored = PotionRestoreWithin(',
     '            const float restored = item.data.RestoredWithin(windowSec);', 'replace'),
    ('R11: a registry scroll view by type called from the overrides', 'src/override/OverrideManager.cpp', '#include "effect/Facets.h"',
     'static const auto* S(const Scroll::ScrollRegistry& r) { return r.GetBestHealingScroll(); }', 'after'),
    ('R11: a comment sending authors to a deleted dump (STALE)', 'src/spell/SpellRegistry.cpp', '#include "Config.h"',
     '      // `hg dump spells` classifies the whole form array and is the complete check.', 'after'),
    ('R11: the old resist check back', 'src/candidate/CandidateFilters.h', '#pragma once',
     '// bool IsResistSpellRedundant(const SpellCandidate&) const;', 'after'),
    ("R5 A: lm from the v3 row's util in the learner's RowFeatures", CL, CL_END,
     '            f[0] = std::log(std::max(static_cast<double>(r.util), 1e-6));', 'after'),
    ("R5 E: the live scorer filters on the old floors' keep flag", US, 'std::stable_sort(scored.begin(), scored.end());',
     '            std::erase_if(scored, [](const ScoredCandidate& s) { return !s.legacyScored; });', 'after'),
    ("R5 F: RankOnChoice boosts the old floors' rows", PC, PC_RANK,
     '        if (lg.Scored()) x.bMu += 1.0;', 'after'),
    ("R4: ln util back in the learner's RowFeatures", CL, CL_END,
     '                f[static_cast<std::size_t>(C::Feature::ln_util)] = 1.0;', 'after'),
    ('R4: ln util back in RankOnChoice', PC, PC_RANK,
     '        x.feat[static_cast<size_t>(C::Feature::ln_util)] = 1.0;', 'after'),
    ("R4: the v3 row's lm taken from the old utility", V3, V3_MU,
     '            r.lm = std::log(e.utility);', 'after'),
    ('R4: the old learner read in ChoiceSubscriber', 'src/learning/ChoiceSubscriber.h', 'if (event.v3Decision) Feed(m_learner, *event.v3Decision);',
     '            if (event.v3Decision && g_featureBanditLearner) Feed(m_learner, *event.v3Decision);', 'replace'),
    ("R4: the alloc input's score from the old utility", 'src/slot/SlotSnapshot.cpp', 'c.score = sc.SlotScore();',
     '            c.score = std::log(sc.utility);', 'replace'),
    ('R3 must-fix 1.1: utility ranks the list again through operator<', SC, SC_LESS,
     '            return Core::RanksBefore(Core::BridgeScore(utility), TieBreakDps(), Core::BridgeScore(other.utility), other.TieBreakDps());', 'replace'),
    ('R3 must-fix 1.1b: operator< on the bare utility', SC, SC_LESS,
     '            return utility > other.utility;', 'replace'),
    ('R3 must-fix 1.2: SlotScore() on the bridged utility', SC, SC_SLOT,
     '            return isRememberedOnly ? Core::kUnrankedScore : Core::BridgeScore(utility);', 'replace'),
    ('R3 must-fix 1.3: a wrapper accessor on the old utility', SC, '// Check if this is a specific candidate type',
     '        [[nodiscard]] float OldU() const noexcept { return utility; }', 'after'),
    ('R3: a bridge call added to the live slot math', 'src/core/SlotScoreMath.h', 'namespace Huginn::Core',
     '    inline SlotScore ProbeScore(float u) noexcept { return BridgeScore(u); }', 'after'),
    ('R3 must-fix 2: the stale reason-from-weights comment back', 'src/candidate/CandidateGenerator.cpp', 'No relevance metadata is stamped here',
     "        // No relevance metadata is stamped here: the per-tick display reason is\n        // derived by the pipeline from the scorer's context weights (#10).", 'replace'),
    ('R3: a qualified read (pointer to member) of utility', PC, PC_CALL,
     '        auto pm = &Scoring::ScoredCandidate::utility; for (auto& sc : ctx.scoredCandidates) sc.score = std::log(sc.*pm);', 'after'),
    ('R3: the cold-start flag read in RankOnChoice', PC, PC_RANK,
     '        if (sc.isColdStartBoosted) x.feat[0] += 1.0;', 'after'),
    ('R3: a Suppress skip put back in RankOnChoice', PC, PC_RANK,
     '        if (g_utilityScorer->GetConfig().favoritesMode == Scoring::FavoritesMode::Suppress && sc.IsFavorited()) continue;', 'after'),
    ('a: utility ranks again in the live pipeline', PC, PC_CALL,
     '        for (auto& sc : ctx.scoredCandidates) sc.score = std::log(sc.utility);', 'after'),
    ('b: the ln_util feature back in RankOnChoice', PC, PC_RANK,
     '        x.feat[0] = std::log(std::max(sc.utility, 1e-6f));', 'after'),
    ('c: the Verbose context breakdown back', IM, 'const double s = assignment.score;',
     '            const float old = scored.breakdown.contextWeight + scored.breakdown.learningScore;', 'after'),
    ('d: utility x context weight in the live scorer', US, 'const auto& p = scored.choice;',
     '            const float u = scored.utility * bd.contextWeight;', 'after'),
    ('e: a second old-learner read in SoakMetrics', SM, SM_INC,
     'static auto s_again = Scoring::Legacy::Counts();', 'after'),
    ('f: the old learner clock called from a display backend', 'src/display/IntuitionBackend.cpp', '#include',
     '#include "learning/legacy/LegacyRun.h"', 'after'),
    ('g: using namespace Legacy, then bare facade calls', IM, 'namespace Huginn::UI',
     'using namespace Huginn::Scoring::Legacy;', 'after'),
    ("h: the Suppress filter input's allowed form changed (budget pattern)", PC, 'g_utilityScorer->GetConfig().favoritesMode == Scoring::FavoritesMode::Suppress);',
     '        g_utilityScorer->GetConfig().favoritesMode != Scoring::FavoritesMode::Suppress);', 'replace'),
    ('i: a breakdown part read in the slot locker', SL, '#include',
     'static float Probe(const Huginn::Scoring::ScoredCandidate& c) { return c.breakdown.contextWeight; }', 'after'),
    ('j: a second fallback ranking call in the pipeline', PC, PC_CALL,
     '        ctx.scoredCandidates = ctx.legacy.FallbackRanking();', 'after'),
    ('k: a kept row read off the pipeline handle elsewhere', 'src/learning/ReachReporter.cpp', '#include',
     'static auto Probe(const Huginn::Pipeline::PipelineContext& ctx) { return ctx.legacy.KeptFor(0); }', 'after'),
    ('the old learner named in the live scorer', US, 'namespace Huginn::Scoring',
     '    static Learning::FeatureBanditLearner* s_probe = nullptr;', 'after'),
    ('topNCandidates read in the pipeline', PC, PC_CALL,
     '        const auto n = g_utilityScorer->GetConfig().topNCandidates;', 'after'),
    ('lambdaMax read in the pipeline', PC, PC_CALL,
     '        const auto l = g_utilityScorer->GetConfig().lambdaMax;', 'after'),
    ('RankOnUtility called in the pipeline', PC, PC_CALL,
     '        for (auto& sc : ctx.scoredCandidates) sc.RankOnUtility(1.0f);', 'after'),
    ('a dead accessor back in the pipeline', PC, PC_CALL,
     '        auto* fb = GetFeatureBanditLearner();', 'after'),
    ('a legacy global in a console command', 'src/console/ConsoleCommands.cpp', 'namespace Huginn::Console',
     '    static auto* s_probe = g_featureBanditLearner.get();', 'after'),
    ('a legacy global in the Debug suite', 'src/Tests.cpp', 'namespace',
     'static auto* s_probe = g_usageMemory.get();', 'after'),
    ('DisplayUtility in the HUD menu', IM, 'namespace Huginn::UI',
     '    static float Probe(float s) { return Huginn::Core::DisplayUtility(s); }', 'after'),
    ('g_legacyScorer in a display backend', 'src/display/WheelerBackend.cpp', '#include',
     'static bool Probe() { return g_legacyScorer != nullptr; }', 'after'),
    ('the potion tier preference back', US, 'namespace Huginn::Scoring',
     '    void ApplyPotionTierPreference();', 'after'),
    ('a Suppress branch back in the live scorer', US, 'const auto& p = scored.choice;',
     '            if (m_config.favoritesMode == FavoritesMode::Suppress) continue;', 'after'),
    ('the potion multiplier back in the live scorer', US, 'namespace Huginn::Scoring',
     '    class PotionDiscriminator;', 'after'),
    ('the elemental window back', 'src/pipeline/PipelineCoordinator.h', '#pragma once',
     'inline bool m_elementalWindowActive = false;', 'after'),
]
INI_PROBES = [
    ('a pruned INI key back', 'configs/Huginn.ini', 'sPotionTierPreference = Lowest'),
    ('0.24.57: the D2 switch back in the shipped INI', 'configs/Huginn.ini', 'bLegacyLearnFeature = false'),
    ('0.24.57: an old context weight back in the shipped INI', 'configs/Huginn.ini', 'fWeightInCombat = 1.0'),
    ('0.24.57: the old section back in the shipped INI', 'configs/Huginn.ini', '[ContextWeights]'),
    ('0.24.57: the shadow switch back in the dMenu JSON', 'Data/SKSE/Plugins/dmenu/customSettings/Huginn.json',
     '{"id": "bShadowLegacy"}'),
]


def mutate(text, anchor, line, mode):
    lines = text.splitlines()
    for i, ln in enumerate(lines):
        if anchor in ln:
            if mode == 'after':
                lines.insert(i + 1, line)
            elif mode == 'delete-next':        # drop the line after the anchor
                del lines[i + 1]
            elif mode == 'delete-block':       # drop the anchor's line through its closing brace
                indent = len(ln) - len(ln.lstrip())
                j = i + 1
                while not (lines[j].strip() == '}' and len(lines[j]) - len(lines[j].lstrip()) == indent):
                    j += 1
                del lines[i:j + 1]
            else:
                lines[i] = line
            return '\n'.join(lines) + '\n'
    raise AssertionError(f'anchor not found: {anchor!r}')


def run(tree, ini):
    sink = io.StringIO()
    bad, paths = rc.check(tree, ini, out=lambda s: sink.write(s + '\n'))
    return bad, paths, sink.getvalue()


def main():
    tree, ini = rc.load_tree(), rc.load_ini()
    failures = 0
    bad, _, report = run(tree, ini)
    if bad:
        print('FAIL baseline: the unmutated tree does not pass\n' + report)
        return 1
    print('ok   baseline: the unmutated tree passes')
    for name, path, anchor, line, mode in PROBES:
        if path not in tree:
            print(f'FAIL {name}: {path} is not in the scanned tree')
            failures += 1
            continue
        t2 = dict(tree)
        t2[path] = mutate(tree[path], anchor, line, mode)
        bad, paths, report = run(t2, ini)
        if bad and path in paths:
            print(f'ok   {name}: caught in {path}')
        else:
            print(f'FAIL {name}: r8_check passed it ({path})\n{report}')
            failures += 1
    for name, path, line in INI_PROBES:
        i2 = dict(ini)
        i2[path] = (ini.get(path) or '') + '\n' + line + '\n'
        bad, paths, _ = run(tree, i2)
        if bad and path in paths:
            print(f'ok   {name}: caught in {path}')
        else:
            print(f'FAIL {name}: r8_check passed it')
            failures += 1
    for f in rc.REQUIRED_INI:   # a moved or renamed INI / dMenu JSON must fail, not pass silently
        i2 = dict(ini)
        i2[f] = None
        bad, paths, _ = run(tree, i2)
        if bad and f in paths:
            print(f'ok   R3: {f} missing: caught')
        else:
            print(f'FAIL R3: {f} missing: r8_check passed it')
            failures += 1
    total = len(PROBES) + len(INI_PROBES) + len(rc.REQUIRED_INI)
    print(f'{total - failures}/{total} probes caught' + ('' if not failures else f'; {failures} FAILED'))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
