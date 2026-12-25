#include "CkCrowdAgent_Neighbors_Processor.h"

#include "CkCrowd/CkCrowd_Log.h"
#include "CkCrowd/CkCrowd_Stats.h"
#include "CkCrowd/Agent/CkCrowdAgent_Utils.h"
#include "CkCrowd/AvoidanceVolume/CkCrowdAvoidanceVolume_Algorithm.h"
#include "CkCrowd/AvoidanceVolume/CkCrowdAvoidanceVolume_Fragment.h"
#include "CkCrowd/AvoidanceVolume/CkCrowdAvoidanceVolume_Utils.h"

#include "CkEcs/EntityLifetime/CkEntityLifetime_Utils.h"
#include "CkEcs/Scheduler/CkProcessorRegistration.h"

#include "CkEcsExt/Transform/CkTransform_Utils.h"

#include "CkPhysics/Velocity/CkVelocity_Utils.h"

#include "CkSpatialQuery/Probe/CkProbe_Fragment.h"

// --------------------------------------------------------------------------------------------------------------------

CK_REGISTER_PROCESSOR(ck::FProcessor_CrowdAgent_NeighborSync);

// --------------------------------------------------------------------------------------------------------------------

DECLARE_CYCLE_STAT(TEXT("Crowd::NeighborSync"), STAT_CkCrowd_NeighborSyncProc, STATGROUP_CkCrowd);
DECLARE_CYCLE_STAT(TEXT("Crowd::NeighborSync (map overlaps)"), STAT_CkCrowd_NeighborSync_MapOverlaps, STATGROUP_CkCrowd);
DECLARE_DWORD_COUNTER_STAT(TEXT("Crowd Overlaps Processed"), STAT_CkCrowd_OverlapsProcessed, STATGROUP_CkCrowd);
DECLARE_DWORD_COUNTER_STAT(TEXT("Crowd Neighbors Kept"), STAT_CkCrowd_NeighborsKept, STATGROUP_CkCrowd);

// --------------------------------------------------------------------------------------------------------------------

namespace ck
{
    struct FProcessor_CrowdAgent_NeighborSync::FOverlapSamples
    {
        struct FSample
        {
            FCk_Handle _Owner;
            FVector _Location = FVector::ZeroVector;
            FVector _Velocity = FVector::ZeroVector;
            const FFragment_CrowdAvoidanceVolume_ProbeRef* _Volume = nullptr;
            ECk_CrowdAvoidanceVolume_TraversalPolicy _Policy = ECk_CrowdAvoidanceVolume_TraversalPolicy::HardExclude;
#if !CK_DISABLE_ENSURE_CHECKS
            TOptional<float> _ValidatedRadius;
#endif
        };

        TMap<FCk_Handle, FSample> _ByProbe;

        static auto
        TrySample(const FCk_Handle& InProbe, const FCk_Handle& InSelf, FSample& OutSample) -> bool
        {
            if (ck::Is_NOT_Valid(InProbe))
            { return false; }

            auto Owner = UCk_Utils_EntityLifetime_UE::Get_LifetimeOwner(InProbe);
            if (ck::Is_NOT_Valid(Owner) || Owner == InSelf)
            { return false; }

            auto Transform = UCk_Utils_Transform_UE::Cast(Owner);
            if (ck::Is_NOT_Valid(Transform))
            { return false; }

            if (UCk_Utils_CrowdAvoidanceVolume_UE::Has(Owner))
            {
                if (NOT Owner.Has<FTag_CrowdAvoidanceVolume_HasRuntime>() ||
                    NOT Owner.Has<FFragment_CrowdAvoidanceVolume_ProbeRef>())
                { return false; }

                OutSample._Volume = &Owner.Get<FFragment_CrowdAvoidanceVolume_ProbeRef>();
                OutSample._Policy = Owner.Get<FFragment_CrowdAvoidanceVolume_Params>().Get_TraversalPolicy();
            }
            else
            {
                // A disabled agent can still overlap until the broadphase catches up.
                if (NOT UCk_Utils_CrowdAgent_UE::Has(Owner) || Owner.Has<FTag_CrowdAgent_Disabled>())
                { return false; }

                OutSample._Location = UCk_Utils_Transform_UE::Get_EntityCurrentLocation(Transform);
                auto Velocity = UCk_Utils_Velocity_UE::Cast(Owner);
                if (ck::IsValid(Velocity))
                { OutSample._Velocity = UCk_Utils_Velocity_UE::Get_CurrentVelocity(Velocity); }
            }

            OutSample._Owner = Owner;
            return true;
        }
    };

    auto
        FProcessor_CrowdAgent_NeighborSync::
        DoTick(TimeType InDeltaT) -> void
    {
        // A packed aisle sees the same probes from many agents. Their source fragments are read-only
        // for this dispatch. Scope the sample lifetime to this pass even when the scheduler pumps twice.
        auto Samples = FOverlapSamples{};
        const auto Scope = TGuardValue<FOverlapSamples*>{_GameThreadSamples, &Samples};
        TParallelProcessor::DoTick(InDeltaT);
    }

    auto
        FProcessor_CrowdAgent_NeighborSync::
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            const FFragment_CrowdAgent_Tunables& InTunables,
            const FFragment_CrowdAgent_ProbeRef& InProbeRef,
            const FFragment_Transform& InTransform,
            const FFragment_CrowdAgent_PathFollow& InPathFollow,
            FFragment_CrowdAgent_NeighborCache& InNeighborCache,
            FFragment_CrowdAgent_AvoidanceVolumeCache& InAvoidanceVolumeCache) const
        -> void
    {
        SCOPE_CYCLE_COUNTER(STAT_CkCrowd_NeighborSyncProc);

        InNeighborCache._Neighbors.Reset();
        InAvoidanceVolumeCache._Obstacles.Reset();

        auto ProbeHandle = InProbeRef.Get_ProbeChild();
        if (ck::Is_NOT_Valid(ProbeHandle) || NOT ProbeHandle.Has<FFragment_Probe>())
        { return; }

        // Runs on worker threads — reads only; the handle debug-info attach is thread-gated in FCk_Handle.
        const auto SelfHandle = ck::MakeHandle(InHandle.Get_Entity(), _TransientEntity);

        const auto SelfLoc = InTransform.Get_Transform().GetLocation();

        // Velocity is optional with a zero fallback, so it is deliberately NOT part of the view.
        auto SelfVelocity = UCk_Utils_Velocity_UE::Cast(SelfHandle);
        const auto SelfVel = ck::IsValid(SelfVelocity)
            ? UCk_Utils_Velocity_UE::Get_CurrentVelocity(SelfVelocity)
            : FVector::ZeroVector;

        const auto& Overlaps = ProbeHandle.Get<FFragment_Probe>().Get_CurrentOverlaps();
        if (Overlaps.Num() == 0)
        { return; }

        INC_DWORD_STAT_BY(STAT_CkCrowd_OverlapsProcessed, Overlaps.Num());

        InNeighborCache._Neighbors.Reserve(Overlaps.Num());

        {
            SCOPE_CYCLE_COUNTER(STAT_CkCrowd_NeighborSync_MapOverlaps);

            // Workers keep independent reads. Only the game thread can access the map.
            auto* Samples = IsInGameThread() ? _GameThreadSamples : nullptr;
            for (const auto& Overlap : Overlaps)
            {
                // A probe overlaps the OTHER PROBE, never the other agent — hence the lifetime-owner hop.
                const auto& OtherProbeChild = Overlap.Get_OtherEntity();
                auto* Sample = Samples ? Samples->_ByProbe.Find(OtherProbeChild) : nullptr;
                auto Local = FOverlapSamples::FSample{};
                if (Sample == nullptr)
                {
                    if (NOT FOverlapSamples::TrySample(OtherProbeChild, SelfHandle, Local))
                    { continue; }

                    Sample = Samples ? &Samples->_ByProbe.Add(OtherProbeChild, Local) : &Local;
                }

                const auto& OtherAgent = Sample->_Owner;
                if (OtherAgent == SelfHandle)
                { continue; }

                if (Sample->_Volume != nullptr)
                {
                    const auto& Runtime = *Sample->_Volume;
                    const auto& Obb = Runtime.Get_AuthoredObb();
#if !CK_DISABLE_ENSURE_CHECKS
                    // Only radius affects expansion. Never reuse a failure or another agent's route decision.
                    const auto Radius = InTunables.Get_Radius();
                    if (NOT Sample->_ValidatedRadius.IsSet() || Sample->_ValidatedRadius.GetValue() != Radius)
                    {
                        const auto RuntimeIsValid = ck::IsValid(Runtime.Get_Markup())
                            && Obb.IsFiniteAndPositive();
                        CK_ENSURE_IF_NOT(RuntimeIsValid,
                            TEXT("CrowdAvoidanceVolume [{}] has runtime state but no valid canonical OBB/markup"),
                            OtherAgent)
                        { continue; }

                        const auto ExpandedObb = crowd_avoidance_volume::MakeEffectiveAgentObb(
                            Obb, Runtime.Get_PaintedObb(), Radius);
                        const auto ExpandedObbIsValid = ExpandedObb.IsFiniteAndPositive();
                        CK_ENSURE_IF_NOT(ExpandedObbIsValid,
                            TEXT("CrowdAvoidanceVolume [{}] produced an invalid agent-expanded OBB"),
                            OtherAgent)
                        { continue; }
                        Sample->_ValidatedRadius = Radius;
                    }
#endif

                    const auto PolicyAllowsInstalledPath =
                        Sample->_Policy ==
                            ECk_CrowdAvoidanceVolume_TraversalPolicy::CostOnly ||
                        (Sample->_Policy ==
                            ECk_CrowdAvoidanceVolume_TraversalPolicy::AvoidIfPossible &&
                         InPathFollow.Get_PlanPhase() == ECk_CrowdAgent_PlanPhase::Permissive);
                    const auto HasInstalledTraversableWalk =
                        PolicyAllowsInstalledPath &&
                        Runtime.Get_ConfirmedOnMesh() &&
                        InPathFollow.Get_ActiveProvider() != ECk_CrowdAgent_PathProvider::VoxelNav &&
                        InHandle.Has<FTag_CrowdAgent_Walking>() &&
                        NOT InHandle.Has<FTag_CrowdAgent_PathPending>() &&
                        NOT InHandle.Has<FTag_CrowdAgent_Flying>();

                    // A confirmed route that deliberately pays this volume's cost owns the motion
                    // decision, including while the body is inside the OBB. Every other state keeps
                    // the local wall: async paint/rebuild, idle or pushed-inside escape, an in-flight
                    // replacement path, VoxelNav (which cannot consume Recast area policy), and hard
                    // exclusion.
                    if (NOT HasInstalledTraversableWalk)
                    {
                        // The cached OBB is canonical: yaw-only scale-one transform plus world extents.
                        // The parallel sampler therefore cannot apply authored scale a second time.
                        InAvoidanceVolumeCache._Obstacles.Emplace(FCk_CrowdAvoidanceVolume_Obstacle{
                            Obb._YawTransform,
                            Obb._WorldHalfExtents});
                    }
                    continue;
                }

                const auto RelativeOffset = Sample->_Location - SelfLoc;
                const auto Distance = static_cast<float>(RelativeOffset.Size());
                const auto RelativeVelocity = Sample->_Velocity - SelfVel;

                InNeighborCache._Neighbors.Emplace(FCk_CrowdAgent_Neighbor{
                    OtherAgent,
                    RelativeOffset,
                    RelativeVelocity,
                    Distance});
            }
        }

        InNeighborCache._Neighbors.Sort([](const FCk_CrowdAgent_Neighbor& A, const FCk_CrowdAgent_Neighbor& B)
        {
            return A.Get_Distance() < B.Get_Distance();
        });

        const auto MaxN = FMath::Max(1, InTunables.Get_MaxNeighborsForSteering());
        if (InNeighborCache._Neighbors.Num() > MaxN)
        {
            InNeighborCache._Neighbors.SetNum(MaxN, EAllowShrinking::No);
        }

        INC_DWORD_STAT_BY(STAT_CkCrowd_NeighborsKept, InNeighborCache._Neighbors.Num());
    }
}

// --------------------------------------------------------------------------------------------------------------------
