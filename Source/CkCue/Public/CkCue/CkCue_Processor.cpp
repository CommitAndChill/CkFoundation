#include "CkCue_Processor.h"

#include "CkCue/CkCue_EntityScript.h"
#include "CkCue/CkCue_Log.h"

#include "CkEcs/EntityScript/CkEntityScript_Fragment_Data.h"
#include "CkEcs/Scheduler/CkProcessorRegistration.h"

// --------------------------------------------------------------------------------------------------------------------

CK_REGISTER_PROCESSOR(ck::FProcessor_Cue_ExecutePendingOwnerConstruction);
CK_REGISTER_PROCESSOR(ck::FProcessor_Cue_ExpirePendingOwnerConstruction);
CK_REGISTER_PROCESSOR(ck::FProcessor_Cue_DropPendingOwnerConstruction);

// --------------------------------------------------------------------------------------------------------------------

namespace ck_cue_subsystem_base
{
    auto ExecuteCueEntityScript_Internal(
        FCk_Handle InOwnerEntity,
        const FGameplayTag& InCueName,
        TSubclassOf<UCk_CueBase_EntityScript> InCueClass,
        const FInstancedStruct& InSpawnParams,
        bool InAuthenticatedPlayerOwner) -> FCk_Handle_PendingEntityScript;
}

// --------------------------------------------------------------------------------------------------------------------

namespace ck
{
    namespace cue_pending_owner
    {
        constexpr auto MaxSecondsWaited = 10.0;

        auto
            Get_CueNames(
                const FFragment_Cue_PendingOwnerConstruction& InPending)
            -> FString
        {
            return FString::JoinBy(InPending._Cues, TEXT(", "),
                [](const FCue_PendingExecution& InCue) { return InCue._CueName.ToString(); });
        }
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_Cue_ExecutePendingOwnerConstruction::
        DoTick(
            TimeType InDeltaT)
        -> void
    {
        _Collected.Reset();

        TProcessor::DoTick(InDeltaT);

        const auto Collected = MoveTemp(_Collected);

        auto Cues = TArray<TPair<HandleType, FCue_PendingExecution>>{};
        for (auto Owner : Collected)
        {
            for (auto& Cue : Owner.Get<FFragment_Cue_PendingOwnerConstruction>()._Cues)
            { Cues.Emplace(Owner, MoveTemp(Cue)); }

            Owner.Remove<FFragment_Cue_PendingOwnerConstruction>();
        }

        Cues.StableSort([](const auto& InA, const auto& InB) { return InA.Value._ArrivalIndex < InB.Value._ArrivalIndex; });

        for (const auto& OwnerAndCue : Cues)
        {
            const auto& Owner = OwnerAndCue.Key;
            const auto& Cue = OwnerAndCue.Value;

            UClass* CueClass = Cue._CueClass.Get();
            if (ck::Is_NOT_Valid(CueClass))
            {
                cue::Warning(TEXT("Dropped cue [{}] for [{}]: its class was unloaded while the owner awaited construction"),
                    Cue._CueName, Owner);
                continue;
            }

            ck_cue_subsystem_base::ExecuteCueEntityScript_Internal(
                Owner, Cue._CueName, CueClass, Cue._SpawnParams, Cue._AuthenticatedPlayerOwner);
        }
    }

    auto
        FProcessor_Cue_ExecutePendingOwnerConstruction::
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InOwner,
            const FFragment_Cue_PendingOwnerConstruction& InPending)
        -> void
    {
        _Collected.Add(InOwner);
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_Cue_ExpirePendingOwnerConstruction::
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InOwner,
            FFragment_Cue_PendingOwnerConstruction& InPending)
        -> void
    {
        InPending._SecondsWaited += InDeltaT.Get_Seconds();

        if (InPending._SecondsWaited < cue_pending_owner::MaxSecondsWaited)
        { return; }

        cue::Warning(TEXT("Dropped [{}] cue(s) [{}] for [{}]: its replication driver did not construct it within [{}s]"),
            InPending._Cues.Num(), cue_pending_owner::Get_CueNames(InPending), InOwner, cue_pending_owner::MaxSecondsWaited);

        InOwner.Remove<FFragment_Cue_PendingOwnerConstruction>();
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_Cue_DropPendingOwnerConstruction::
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InOwner,
            const FFragment_Cue_PendingOwnerConstruction& InPending)
        -> void
    {
        cue::Log(TEXT("Dropped [{}] cue(s) [{}] for [{}]: the owner ended play before its parked cues ran"),
            InPending._Cues.Num(), cue_pending_owner::Get_CueNames(InPending), InOwner);
    }
}
