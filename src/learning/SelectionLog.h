#pragma once

#include "EquipEvent.h"

namespace Huginn::Learning
{
    // =========================================================================
    // SELECTION LOG - the debug log's line for a confirmed selection
    // =========================================================================
    // Logging only; changes nothing. Written at each CONFIRMED selection
    // (SelectionTracker), from the pipeline run captured when the player
    // chose -- a readable header and the page:
    //   [Selection] Confirmed 0003EADE 'Potion of Healing' src=Hotkey via=key s3
    //               kind=consume (consumed, 1320ms) rank=3 mu=+1.23
    //               class=HealingAny over=0003EAE3 '...' shown=7 page=0
    //               age=40ms gen=2
    //   [Selection]   s2 * 0003EADE 'Potion of Healing' class=HealingAny rank=3 mu=+1.23
    //   [Selection]   s0 = 0003EAE3 'Potion of Minor Healing' class=HealingAny ...
    //   [Selection]   s1   00012EB7 'Iron Sword' [O] class=WeaponsMelee rank=1 ...
    // `*` is the chosen item, `=` an item shown for the same class -- the
    // would-be negatives -- and `over` the best-ranked of those. [O] [W] [R]
    // mark an override, wildcard or Remembrance slot. "Class" is the primary
    // slot class (SlotClassifier::Classify), which pairs a healing spell with
    // a health potion.
    //
    // The record the learner and the fit read is the selection log v3's
    // (SelectionLogV3). 0.24.57: Huginn_Selections.jsonl (v2: the old
    // engine's score breakdown, its learner's predictions and the press-time
    // features) retired with the old engine, and with it the old learner's
    // `reward` and `pred` on these lines.
    // =========================================================================
    namespace SelectionLog
    {
        /// Logs a confirmed selection to the debug log. `how` = what confirmed it.
        void LogConfirmed(const EquipEvent& event, const char* how);
    }
}
