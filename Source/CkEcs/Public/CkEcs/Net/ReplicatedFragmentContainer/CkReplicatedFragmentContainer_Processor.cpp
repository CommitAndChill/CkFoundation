#include "CkReplicatedFragmentContainer_Processor.h"

#include "CkCore/Ensure/CkEnsure.h"

#include "CkEcs/CkEcsLog.h"
#include "CkEcs/EntityScript/CkEntityScript.h"
#include "CkEcs/EntityScript/CkEntityScript_Fragment.h"
#include "CkEcs/Persistence/CkPersistenceHydration_Processor.h" // ck::PendingApplyTimeoutSeconds
#include "CkEcs/Scheduler/CkProcessorRegistration.h"

#include <HAL/PlatformTime.h> // FPlatformTime::Seconds — the apply timeout is a WALL-clock watchdog

// --------------------------------------------------------------------------------------------------------------------

CK_REGISTER_PROCESSOR(ck::FProcessor_ReplicatedFragments_Dispatch);

namespace ck
{
    auto
        FProcessor_ReplicatedFragments_Dispatch::
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            const TObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep>& InDriver) const
        -> void
    {
        // Defer entities composed this frame: their feature Setups drain in the pump AFTER FGroup_DeferredApply,
        // so applying now would be stomped. The pending tag stays; the pump (post-Setup) applies.
        if (InHandle.Has<FTag_EntityScript_ConstructedThisFrame>())
        { return; }

        if (ck::Is_NOT_Valid(InDriver))
        {
            InHandle.Remove<FTag_RepFragments_PendingApply>();
            return;
        }

        auto& Fragments = InDriver->_Fragments;

        for (const auto& Removed : Fragments._PendingRemovals)
        {
            const auto* Handler = FCk_PersistenceHandlerRegistry::Resolve(Removed.GetScriptStruct());
            if (Handler == nullptr || NOT Handler->NetRemove)
            { continue; }

            Handler->NetRemove(InHandle);
        }
        Fragments._PendingRemovals.Reset();

        auto AnyStillPending = false;

        for (auto& Entry : Fragments._Items)
        {
            if (NOT Entry._PendingApply)
            { continue; }

            const auto* Handler = FCk_PersistenceHandlerRegistry::Resolve(Entry.Data.GetScriptStruct());
            if (Handler == nullptr || NOT Handler->NetApply)
            {
                // Defensive: an entry can only become pending if its handler had Apply at marking
                // time, so this indicates registry churn. Drop rather than retry forever.
                Entry._PendingApply = false;
                continue;
            }

            const auto OldData = Entry._WasEverApplied
                ? TOptional<FInstancedStruct>{Entry._LastAppliedData}
                : TOptional<FInstancedStruct>{};

            const auto ApplyResult = Handler->NetApply(InHandle, Entry.Data, OldData);
            if (ApplyResult == ECk_Persistence_ApplyResult::Applied)
            {
                Entry._PendingApply = false;
                Entry._PendingSinceRealTimeSeconds = 0.0;
                Entry._LastAppliedData = Entry.Data;
                Entry._WasEverApplied = true;
                continue;
            }

            if (ApplyResult == ECk_Persistence_ApplyResult::Rejected)
            {
                Entry._PendingApply = false;
                Entry._PendingSinceRealTimeSeconds = 0.0;
                continue;
            }

            // WALL time, mirroring the hydration dispatcher: a snapshot load freezes game time for its whole
            // duration, and a timeout that cannot expire during the window it bounds is not a timeout.
            const auto NowRealTimeSeconds = FPlatformTime::Seconds();
            if (Entry._PendingSinceRealTimeSeconds == 0.0)
            { Entry._PendingSinceRealTimeSeconds = NowRealTimeSeconds; }

            const auto PendingForSeconds = NowRealTimeSeconds - Entry._PendingSinceRealTimeSeconds;

            if (PendingForSeconds >= PendingApplyTimeoutSeconds)
            {
                const auto TypeName = ck::IsValid(Entry.Data.GetScriptStruct())
                    ? Entry.Data.GetScriptStruct()->GetName()
                    : FString{TEXT("<invalid type>")};

                const auto Description = Handler->DescribeNotReady
                    ? Handler->DescribeNotReady(InHandle, Entry.Data) : FString{};
                const auto WaitingOn = Description.IsEmpty()
                    ? FString{TEXT("the feature it targets was never composed on this client")}
                    : ck::Format_UE(TEXT("waiting on {}"), Description);

                const auto NumDrops = TryAdmit_RepFragmentDropLine(InHandle, TypeName, NowRealTimeSeconds);

                if (NumDrops.IsSet())
                {
                    const auto* Script = ck::IsValid(InHandle, ck::IsValid_Policy_IncludePendingKill{}) && InHandle.Has<FFragment_EntityScript>()
                        ? InHandle.Get<FFragment_EntityScript, ck::IsValid_Policy_IncludePendingKill>().Get_Script().Get()
                        : nullptr;

                    ck::ecs::Display(
                        TEXT("[RepFragmentDrop] fragment=[{}] entity=[{}] script=[{}] waited=[{}]s count=[{}] reason=[{}]"),
                        TypeName, InHandle, ck::IsValid(Script) ? Script->GetClass()->GetName() : FString{TEXT("none")},
                        PendingForSeconds, *NumDrops, WaitingOn);
                }

                CK_TRIGGER_ENSURE(
                    TEXT("Replicated fragment [{}] on entity [{}] was never applied: Apply kept "
                         "returning NotReady for [{}]s — {}. Dropping the entry."),
                    TypeName, InHandle, PendingForSeconds, WaitingOn);

                Entry._PendingApply = false;
                Entry._PendingSinceRealTimeSeconds = 0.0;
                continue;
            }

            AnyStillPending = true;
        }

        if (NOT AnyStillPending)
        { InHandle.Remove<FTag_RepFragments_PendingApply>(); }
    }
}

// --------------------------------------------------------------------------------------------------------------------
