#pragma once

#include <cstdint>

namespace Huginn::Persist
{
   // =========================================================================
   // SKSE cosave callbacks -- one registration for every record
   // =========================================================================
   // Unique ID 'QCNO' (as before). Saved and loaded:
   //   HCID  the character and its learning clock (persist/CharacterRecord.h)
   //   THTA, BIAS, DISC  the choice learner's theta, b and the discovery
   //         boost's sets (persist/ChoiceSerializer.h)
   // 0.24.57: BNDW, the old learner's record, retired with the old engine:
   // no longer written, and an old save's BNDW is skipped (one info line).
   // Moved here from persist/BanditSerializer.cpp, which it retired with.
   // =========================================================================

   inline constexpr uint32_t kUniqueID = 'QCNO';   // 'ONCQ' on disk

   // The old learner's record type: read past, never written (0.24.57).
   inline constexpr uint32_t kRecordType_RetiredBanditWeights = 'WDNB';   // 'BNDW' on disk

   // Register Save/Load/Revert callbacks with SKSE serialization interface.
   // Must be called from SKSEPlugin_Load (before any save/load events fire).
   void RegisterSerialization();
}
