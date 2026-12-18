#include "CkEntityReplicationDriver_Processor.h"

#include "CkCore/Algorithms/CkAlgorithms.h"

#include "CkEcs/CkEcsLog.h"
#include "CkEcs/EntityScript/CkEntityScript_Utils.h"

#include "CkEcs/Net/EntityReplicationDriver/CkEntityReplicationDriver_Utils.h"
#include "CkEcs/Net/ReplicatedFragmentContainer/CkReplicatedFragmentContainer.h" // FTag_RepFragments_PendingApply (stall report)
#include "CkEcs/Persistence/CkPersistenceHydration.h"                            // FFragment_PendingHydration (stall report)
#include "CkEcs/Scheduler/CkProcessorRegistration.h"

#include <HAL/PlatformTime.h> // FPlatformTime::Seconds — the stall report is a WALL-clock watchdog

// --------------------------------------------------------------------------------------------------------------------

CK_REGISTER_PROCESSOR(ck::FProcessor_ReplicationDriver_FireOnDependentReplicationComplete);
CK_REGISTER_PROCESSOR(ck::FProcessor_ReplicationDriver_ReportOwnerCommitWait);

namespace ck
{
    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_ReplicationDriver_FireOnDependentReplicationComplete::
        ForEachEntity(
            TimeType /*InDeltaT*/,
            HandleType InHandle)
        -> void
    {
        // Do not fire until every replicated-fragment / hydration payload on this entity AND its
        // lifetime-dependents has drained, or a consumer reads pre-apply state. The fire tag stays set
        // (it is also MarkedDirtyBy) so the same-frame pump and the next tick retry.
        if (UCk_Utils_EntityReplicationDriver_UE::Get_HasUndrainedReplicatedFragments_IncludingDependents(InHandle))
        {
            auto& Stall = InHandle.AddOrGet<FFragment_RepDriver_FireGateStall>();

            // WALL time, like the two dispatcher timeouts this threshold is calibrated against: a snapshot load
            // freezes game time for its whole duration, and a stall reporter that stops with the world it is
            // watching stays silent through exactly the window the report is for.
            const auto NowRealTimeSeconds = FPlatformTime::Seconds();
            if (Stall._StalledSinceRealTimeSeconds == 0.0)
            { Stall._StalledSinceRealTimeSeconds = NowRealTimeSeconds; }

            const auto StalledForSeconds = NowRealTimeSeconds - Stall._StalledSinceRealTimeSeconds;

            constexpr auto StallReportThresholdSeconds = 10.0; // past every dispatcher timeout (5s dev / 2s shipping)
            if (NOT Stall._Reported && StalledForSeconds > StallReportThresholdSeconds)
            {
                Stall._Reported = true;
                const auto Blocker =
                    UCk_Utils_EntityReplicationDriver_UE::TryGet_FirstUndrainedReplicatedFragmentsEntity_IncludingDependents(InHandle);
                const auto BlockedByPendingApply = ck::IsValid(Blocker) && Blocker.Has<FTag_RepFragments_PendingApply>();
                const auto BlockedByPendingHydration = ck::IsValid(Blocker) && Blocker.Has<FFragment_PendingHydration>();

                CK_TRIGGER_ENSURE(TEXT("OnReplicationComplete for [{}] has been gate-held for over [{}]s by [{}] "
                    "(PendingApply [{}], PendingHydration [{}]) — an undrained entry no dispatcher on this net mode "
                    "drains. Every consumer awaiting OnReplicationComplete on this entity (e.g. "
                    "UCk_EntityBridge_ActorComponent_UE::Promise_OnEntityReady) will never fire."),
                    InHandle, StallReportThresholdSeconds, Blocker, BlockedByPendingApply, BlockedByPendingHydration);
            }
            return;
        }

        InHandle.Try_Remove<FFragment_RepDriver_FireGateStall>();
        InHandle.Remove<MarkedDirtyBy>();

        if (NOT UUtils_Signal_OnReplicationComplete::HasFiredAtLeastOnce(InHandle))
        {
            ck::ecs::Verbose(TEXT("[EcsReadyPromise] Broadcasting OnReplicationComplete for [{}]"), InHandle);
            UUtils_Signal_OnReplicationComplete::Broadcast(InHandle, ck::MakePayload(InHandle));
        }

        UUtils_Signal_OnDependentsReplicationComplete::Broadcast(InHandle, ck::MakePayload(InHandle));
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_ReplicationDriver_ReportOwnerCommitWait::
        DoTick(
            TimeType InDeltaT)
        -> void
    {
        TProcessor::DoTick(InDeltaT);

        const auto MissedResumes = MoveTemp(_MissedResumes);

        for (const auto& MissedResume : MissedResumes)
        {
            auto* Driver = MissedResume.Get();

            if (ck::Is_NOT_Valid(Driver))
            { continue; }

            Driver->DoResume_FromOwningEntityDriver();
        }
    }

    auto
        FProcessor_ReplicationDriver_ReportOwnerCommitWait::
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            FFragment_EntityReplicationDriver_AwaitingOwnerCommit& InWait)
        -> void
    {
        auto* Driver = InWait._Driver.Get();

        if (ck::Is_NOT_Valid(Driver))
        {
            InHandle.Remove<FFragment_EntityReplicationDriver_AwaitingOwnerCommit>();
            return;
        }

        const auto* OwningEntityDriver = Driver->_ParkedOnOwningEntityDriver.Get();
        const auto OwnerHasCommitted = ck::IsValid(OwningEntityDriver) && OwningEntityDriver->Get_HasPublishedReplicationData();

        CK_ENSURE_IF_NOT(NOT OwnerHasCommitted,
            TEXT("Replicated driver [{}] is still parked on owner driver [{}], which has committed: its resume was "
                "missed. Resuming it now."), Driver, OwningEntityDriver)
        {
            _MissedResumes.Emplace(Driver);
            return;
        }

        InWait._SecondsWaited += InDeltaT.Get_Seconds();

        constexpr auto ReportAfterSeconds = 10.0;

        if (InWait._Reported || InWait._SecondsWaited < ReportAfterSeconds)
        { return; }

        InWait._Reported = true;

        if (ck::Is_NOT_Valid(OwningEntityDriver))
        {
            ck::ecs::Warning(TEXT("Replicated driver [{}] is still waiting for its owner driver to commit after [{}]s: the "
                "owner driver is gone. Entity [{}] stays unconstructed until new replication data names an owner."),
                Driver, InWait._SecondsWaited, InHandle);
            return;
        }

        ck::ecs::Warning(TEXT("Replicated driver [{}] is still waiting for its owner driver to commit after [{}]s: owner [{}], "
            "{}. Entity [{}] stays unconstructed until it does."),
            Driver, InWait._SecondsWaited, OwningEntityDriver, OwningEntityDriver->Get_ConstructionHoldReason(), InHandle);
    }
}

// --------------------------------------------------------------------------------------------------------------------

