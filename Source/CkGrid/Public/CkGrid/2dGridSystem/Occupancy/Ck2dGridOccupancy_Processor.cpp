#include "Ck2dGridOccupancy_Processor.h"

#include "Ck2dGridOccupancy_Utils.h"

#include "CkGrid/2dGridSystem/Cell/Ck2dGridCell_Fragment.h"
#include "CkGrid/2dGridSystem/Grid/Ck2dGridSystem_Fragment.h"
#include "CkGrid/2dGridSystem/Grid/Ck2dGridSystem_Utils.h"
#include "CkGrid/2dGridSystem/Placement/Ck2dGridPlacement_Fragment.h"
#include "CkGrid/CkGrid_Log.h"

#include "CkCore/Algorithms/CkAlgorithms.h"

#include "CkEcs/EntityLifetime/CkEntityLifetime_Utils.h"
#include "CkEcs/Net/CkNet_Utils.h"
#include "CkEcs/Net/EntityReplicationDriver/CkEntityReplicationDriver_Utils.h"
#include "CkEcs/Scheduler/CkProcessorRegistration.h"

#include "CkRecord/Record/CkRecord_Utils.h"

CK_REGISTER_PROCESSOR(ck::FProcessor_2dGridOccupancy_MarkGridOnPlacementEndPlay);
CK_REGISTER_PROCESSOR(ck::FProcessor_2dGridOccupancy_StampCells);
CK_REGISTER_PROCESSOR(ck::FProcessor_2dGridOccupancy_AuditStamps);
CK_REGISTER_PROCESSOR(ck::FProcessor_2dGridOccupancy_Replicate);
CK_REGISTER_PROCESSOR(ck::FProcessor_2dGridOccupancy_SyncReplication);

// --------------------------------------------------------------------------------------------------------------------

namespace ck_2d_grid_occupancy_processor
{
    constexpr auto DesiredCellsScratchMaxBytes = 256 * 1024;

    // True when the grid's valid placements, in record order, are exactly the ones its stamps were built from.
    auto
        Get_IsStampedPlacementListCurrent(
            const FCk_Handle& InGrid,
            const TArray<FCk_Handle_2dGridPlacement>& InStampedPlacements)
        -> bool
    {
        auto PlacementCount = 0;
        auto AllMatch = true;

        ck::RecordOf_GridPlacements_Utils::ForEach_ValidEntry(InGrid,
        [&](FCk_Handle_2dGridPlacement InPlacement)
        {
            AllMatch = AllMatch
                && InStampedPlacements.IsValidIndex(PlacementCount)
                && InStampedPlacements[PlacementCount] == InPlacement;
            ++PlacementCount;
        });

        return AllMatch && PlacementCount == InStampedPlacements.Num();
    }
}

// --------------------------------------------------------------------------------------------------------------------

namespace ck
{
    auto
        FProcessor_2dGridOccupancy_MarkGridOnPlacementEndPlay::
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            const FFragment_2dGridPlacement_Params& InParams)
        -> void
    {
        // A grid that is itself tearing down is not stamped again (StampCells ignores pending kill).
        auto Grid = InParams.Get_Grid();
        if (ck::Is_NOT_Valid(Grid))
        { return; }

        Grid.AddOrGet<FTag_2dGridOccupancy_NeedsStamp>();
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_2dGridOccupancy_StampCells::
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            FFragment_2dGridOccupancy& In2dGridOccupancy) const
        -> void
    {
        InHandle.Remove<MarkedDirtyBy>();

        auto GridBase = FCk_Handle{InHandle};
        auto& StampedPlacements = In2dGridOccupancy._StampedPlacements;

        // An add and a removal inside one tick can leave the list unchanged; then the stamps already hold.
        if (ck_2d_grid_occupancy_processor::Get_IsStampedPlacementListCurrent(GridBase, StampedPlacements))
        { return; }

        auto Desired = MoveTemp(In2dGridOccupancy._DesiredCellsScratch);
        Desired.Reset();
        StampedPlacements.Reset();

        RecordOf_GridPlacements_Utils::ForEach_ValidEntry(GridBase,
        [&](FCk_Handle_2dGridPlacement InPlacement)
        {
            StampedPlacements.Add(InPlacement);

            const auto& Params = InPlacement.Get<FFragment_2dGridPlacement_Params>();
            for (const auto& Coord : Params.Get_Cells())
            {
                Desired.Add(Coord, InPlacement);
            }
        });

        for (const auto& StampedPair : In2dGridOccupancy._StampedCells)
        {
            if (Desired.Contains(StampedPair.Key))
            { continue; }

            auto Cell = UCk_Utils_2dGridSystem_UE::Get_CellAt(InHandle, StampedPair.Key);
            if (ck::Is_NOT_Valid(Cell))
            { continue; }

            Cell.Remove<FTag_2dGridCell_Occupied>();

            if (Cell.Has<FFragment_2dGridCell_Occupancy>())
            { Cell.Get<FFragment_2dGridCell_Occupancy>()._Placement = FCk_Handle_2dGridPlacement{}; }
        }

        for (const auto& DesiredPair : Desired)
        {
            const auto* MaybeStamped = In2dGridOccupancy._StampedCells.Find(DesiredPair.Key);
            if (MaybeStamped != nullptr && *MaybeStamped == DesiredPair.Value)
            { continue; }

            auto Cell = UCk_Utils_2dGridSystem_UE::Get_CellAt(InHandle, DesiredPair.Key);
            if (ck::Is_NOT_Valid(Cell))
            { continue; }

            Cell.AddOrGet<FTag_2dGridCell_Occupied>();
            Cell.AddOrGet<FFragment_2dGridCell_Occupancy>()._Placement = DesiredPair.Value;
        }

        Swap(In2dGridOccupancy._StampedCells, Desired);

        if (Desired.GetAllocatedSize() > ck_2d_grid_occupancy_processor::DesiredCellsScratchMaxBytes)
        { Desired.Empty(); }
        else
        { Desired.Reset(); }

        In2dGridOccupancy._DesiredCellsScratch = MoveTemp(Desired);
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_2dGridOccupancy_AuditStamps::
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            const FFragment_2dGridOccupancy& In2dGridOccupancy)
        -> void
    {
        // The walk is validation-only, so it lives in the predicate and goes away with the ensure checks.
        CK_ENSURE_IF_NOT(ck_2d_grid_occupancy_processor::Get_IsStampedPlacementListCurrent(
                FCk_Handle{InHandle}, In2dGridOccupancy._StampedPlacements),
            TEXT("Grid [{}] has a placement set its cells were not stamped from, and nothing marked it with "
                 "FTag_2dGridOccupancy_NeedsStamp. Some path added or removed a placement without going through "
                 "Request_AddPlacement or the placement's EndPlay. Re-marking the grid so its cells converge."),
            InHandle)
        {
            InHandle.AddOrGet<FTag_2dGridOccupancy_NeedsStamp>();
            return;
        }
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_2dGridOccupancy_Replicate::
        ForEachEntity(
            TimeType,
            HandleType InHandle) const
        -> void
    {
        auto GridBase = FCk_Handle{InHandle};

        const auto Produced = UCk_Utils_Net_UE::TryProduce<FCk_RepData_2dGridPlacements>(GridBase);
        if (Produced.IsSet())
        { UCk_Utils_Net_UE::TryUpdateContainerFragment<FCk_RepData_2dGridPlacements>(GridBase, *Produced); }

        InHandle.Remove<MarkedDirtyBy>();
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_2dGridOccupancy_SyncReplication::
        ForEachEntity(
            TimeType,
            HandleType InHandle,
            const FFragment_2dGridOccupancy_SyncReplication& InSync) const
        -> void
    {
        const auto& In2dGridOccupancy  = InSync.Get_PlacementsToReplicate();
        const auto& InPrevious = InSync.Get_PlacementsToReplicate_Previous();

        if (In2dGridOccupancy == InPrevious)
        {
            InHandle.Remove<FFragment_2dGridOccupancy_SyncReplication>();
            return;
        }

        // Diffing by occupant alone would miss a same-occupant re-place (move/rotate keeps the
        // occupant, changes anchor/cells), so an occupant whose ENTRY changed is torn down and re-added.
        const auto ByOccupant = &FCk_2dGridPlacement_ReplicatedEntry::Get_Occupant;
        const auto OccupantsGone = ck::algo::Except(InPrevious, In2dGridOccupancy, ByOccupant);

        auto Grid = InHandle;

        const auto TearDownOccupant = [&](const FCk_Handle& InOccupant)
        {
            auto Existing = UCk_Utils_2dGridOccupancy_UE::Get_PlacementForOccupant(InOccupant);
            if (ck::Is_NOT_Valid(Existing))
            { return; }
            UCk_Utils_2dGridOccupancy_UE::Request_RemovePlacement(Existing, {});
        };

        for (const auto& Entry : OccupantsGone)
        { TearDownOccupant(Entry.Get_Occupant()); }

        // Request_AddPlacement is the raw, un-authority-gated data layer; clients only mirror
        // replicated state and never originate a placement.
        for (const auto& Entry : In2dGridOccupancy)
        {
            const auto* Prev = InPrevious.FindByPredicate([&](const FCk_2dGridPlacement_ReplicatedEntry& InPrev)
            { return InPrev.Get_Occupant() == Entry.Get_Occupant(); });

            if (Prev != nullptr && *Prev == Entry)
            { continue; }

            // Re-place over a changed occupant: drop the stale placement so the new footprint is clean.
            TearDownOccupant(Entry.Get_Occupant());

            auto Occupant = Entry.Get_Occupant();
            UCk_Utils_2dGridOccupancy_UE::Request_AddPlacement(
                Grid, Occupant, Entry.Get_Anchor(), Entry.Get_Rotation(), Entry.Get_Cells(), {});
        }

        InHandle.Remove<FFragment_2dGridOccupancy_SyncReplication>();
    }
}

// --------------------------------------------------------------------------------------------------------------------
