#pragma once

#include "Ck2dGridOccupancy_Fragment.h"

#include "CkEcs/Processor/CkProcessor.h"
#include "CkEcs/Processor/CkProcessor_NetModePolicy.h"
#include "CkEcs/Scheduler/CkProcessorGroups.h"

#include "CkGrid/2dGridSystem/Grid/Ck2dGridSystem_Fragment_Data.h"
#include "CkGrid/2dGridSystem/Placement/Ck2dGridPlacement_Fragment.h"

// --------------------------------------------------------------------------------------------------------------------

namespace ck
{
    // A grid's valid placement set changes only when a placement is added (Request_AddPlacement) or
    // leaves it (the placement reaches Teardown, which ends Policy_Default validity). Both mark the grid
    // with FTag_2dGridOccupancy_NeedsStamp: the add synchronously, the removal from the placement's
    // EndPlay window below, whatever destroyed it. Nothing else changes the stamps: a placement's cells
    // are written once, at creation, and a move or rotate is a new placement entity.
    //
    // A placement destroyed on tick N is marked in that tick's EndPlay group and reads invalid from
    // tick N+1, so the un-stamp lands on tick N+1, as it did when this processor ran on every grid.
    class CKGRID_API FProcessor_2dGridOccupancy_MarkGridOnPlacementEndPlay : public ck_exp::TProcessor<
            FProcessor_2dGridOccupancy_MarkGridOnPlacementEndPlay,
            FCk_Handle_2dGridPlacement,
            TReadOnly<FFragment_2dGridPlacement_Params>,
            CK_IF_END_PLAY>
    {
    public:
        using Group = FGroup_EndPlay;

    public:
        using TProcessor::TProcessor;

    public:
        static auto
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            const FFragment_2dGridPlacement_Params& InParams) -> void;
    };

    // --------------------------------------------------------------------------------------------------------------------

    // SkipPump keeps the stamp on the main pass only, the same frame timing as the un-gated version.
    class CKGRID_API FProcessor_2dGridOccupancy_StampCells : public ck_exp::TProcessor<
            FProcessor_2dGridOccupancy_StampCells,
            FCk_Handle_2dGridSystem,
            TReadWrite<FFragment_2dGridOccupancy>,
            FTag_2dGridOccupancy_NeedsStamp,
            CK_IGNORE_PENDING_KILL>
    {
    public:
        using Group = FGroup_Gameplay;
        using MarkedDirtyBy = FTag_2dGridOccupancy_NeedsStamp;
        static constexpr auto PumpPolicy = ECk_ProcessorPumpPolicy::SkipPump;

    public:
        using TProcessor::TProcessor;

    public:
        auto
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            FFragment_2dGridOccupancy& In2dGridOccupancy) const -> void;
    };

    // --------------------------------------------------------------------------------------------------------------------

    // Bounded escape for the gate above. At a low rate, an unmarked grid's valid placements are compared
    // with the list its stamps were built from. A difference means a path changed the placement set
    // without marking the grid: that is a bug, so it ensures, and it re-marks the grid so the cells
    // converge on the next tick instead of never. It is ensure-scoped: where ensure checks are compiled
    // out, so are the compare and the re-mark.
    class CKGRID_API FProcessor_2dGridOccupancy_AuditStamps : public ck_exp::TProcessor<
            FProcessor_2dGridOccupancy_AuditStamps,
            FCk_Handle_2dGridSystem,
            TReadOnly<FFragment_2dGridOccupancy>,
            TExclude<FTag_2dGridOccupancy_NeedsStamp>,
            CK_IGNORE_PENDING_KILL>
    {
    public:
        using Group = FGroup_Gameplay;
        using RunAfter = TDepList<FProcessor_2dGridOccupancy_StampCells>;
        static constexpr FCk_Time TickRate = ck::time::Seconds(2.0);
        static constexpr auto TickCatchUpPolicy = ECk_ProcessorTickCatchUp::SampleLatestOnly;

    public:
        using TProcessor::TProcessor;

    public:
        static auto
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            const FFragment_2dGridOccupancy& In2dGridOccupancy) -> void;
    };

    // --------------------------------------------------------------------------------------------------------------------

    class CKGRID_API FProcessor_2dGridOccupancy_Replicate : public ck_exp::TProcessor<
            FProcessor_2dGridOccupancy_Replicate,
            FCk_Handle_2dGridSystem,
            FTag_2dGridOccupancy_MayRequireReplication,
            CK_IGNORE_PENDING_KILL>
    {
    public:
        using Group = FGroup_Replication;
        static constexpr auto NetModeRequirement = ECk_ProcessorNetModeRequirement::AuthorityOnly;
        using MarkedDirtyBy = FTag_2dGridOccupancy_MayRequireReplication;

    public:
        using TProcessor::TProcessor;

    public:
        auto
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle) const -> void;
    };

    // --------------------------------------------------------------------------------------------------------------------

    // Clients NEVER originate placements — this only mirrors replicated state.
    class CKGRID_API FProcessor_2dGridOccupancy_SyncReplication : public ck_exp::TProcessor<
            FProcessor_2dGridOccupancy_SyncReplication,
            FCk_Handle_2dGridSystem,
            TReadOnly<FFragment_2dGridOccupancy_SyncReplication>,
            CK_IGNORE_PENDING_KILL>
    {
    public:
        using Group = FGroup_Gameplay;
        static constexpr auto NetModeRequirement = ECk_ProcessorNetModeRequirement::ClientOnly;
        using MarkedDirtyBy = FFragment_2dGridOccupancy_SyncReplication;

    public:
        using TProcessor::TProcessor;

    public:
        auto
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            const FFragment_2dGridOccupancy_SyncReplication& InSync) const -> void;
    };
}

// --------------------------------------------------------------------------------------------------------------------
