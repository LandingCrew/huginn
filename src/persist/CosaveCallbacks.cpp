#include "CosaveCallbacks.h"
#include "CharacterRecord.h"    // HCID
#include "ChoiceSerializer.h"   // THTA / BIAS / DISC
#include "Globals.h"

namespace Huginn::Persist
{
   // -------------------------------------------------------------------------
   // SKSE callbacks
   // -------------------------------------------------------------------------

   static void SaveCallback(SKSE::SerializationInterface* a_intfc)
   {
      // THTA / BIAS / DISC, then HCID last (0.24.22): its learning clock is
      // read after every export above, so it is never older than the
      // learning they wrote.
      SaveChoiceRecords(a_intfc);
      SaveCharacterRecord(a_intfc);
   }

   static void LoadCallback(SKSE::SerializationInterface* a_intfc)
   {
      ResetPendingCharacter();
      ResetPendingChoice();

      uint32_t type, version, length;
      while (a_intfc->GetNextRecordInfo(type, version, length)) {
         switch (type) {
         case kRecordType_CharacterID:
            LoadCharacterRecord(a_intfc, version);
            break;
         case kRecordType_RetiredBanditWeights:
            // 0.24.57: the old learner's record, from a save made before it
            // retired. Skipped (SKSE moves past an unread record).
            logger::info("[Cosave] BNDW (the retired old learner, {} bytes) skipped"sv, length);
            break;
         case kRecordType_Theta:
            LoadThetaRecord(a_intfc, version, length);
            break;
         case kRecordType_Bias:
            LoadBiasRecord(a_intfc, version, length);
            break;
         case kRecordType_Discovery:
            LoadDiscoveryRecord(a_intfc, version, length);
            break;
         default:
            logger::warn("[Cosave] Unknown record type {:08X} — skipping"sv, type);
            break;
         }
      }
   }

   // Revert (before every load, and on a new game): only the pending
   // buffers are dropped (0.22.11). The learner in memory stays until the
   // load decides (persist/CharacterRecord.h DecideCharacterLoad), so a
   // death-and-reload keeps what it learned since the save.
   static void RevertCallback([[maybe_unused]] SKSE::SerializationInterface* a_intfc)
   {
      ResetPendingCharacter();
      ResetPendingChoice();
      // 0.24.14: no discovery-boost gains until the load's prime (Main.cpp
      // step 6c): nothing this load restores may count as newly gained.
      if (g_choiceLearner) g_choiceLearner->SuspendDiscovery();
      logger::debug("[Cosave] Revert: learner kept until the load decides"sv);
   }

   // -------------------------------------------------------------------------
   // Public API
   // -------------------------------------------------------------------------

   void RegisterSerialization()
   {
      auto* intfc = SKSE::GetSerializationInterface();
      intfc->SetUniqueID(kUniqueID);
      intfc->SetSaveCallback(SaveCallback);
      intfc->SetLoadCallback(LoadCallback);
      intfc->SetRevertCallback(RevertCallback);
   }
}
