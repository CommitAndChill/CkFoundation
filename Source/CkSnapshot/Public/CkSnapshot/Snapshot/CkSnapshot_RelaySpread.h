#pragma once

#include "CkCore/Macros/CkMacros.h"
#include "CkSnapshot/SaveGame/CkSnapshot_Header.h"

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"

// --------------------------------------------------------------------------------------------------------------------

// Which live relay channel each saved dependent of a relay group is rebuilt under. Rationale: CkSnapshot/CLAUDE.md.
namespace ck::snapshot::relay_spread
{
    struct FDependent
    {
        uint32 _SavedId = 0;
        // Rows that replicate through the dependent's channel, itself included. 0 when it owns its own Actor.
        int32 _Weight = 0;
    };

    struct FHostedRows
    {
        // The rows the loader rebuilds directly under a channel, in table order.
        TArray<FDependent> _Dependents;
        // Every row below a dependent, and the dependent itself, to that dependent's saved id.
        TMap<uint32, uint32> _DependentByRow;
    };

    struct FChannelLoad
    {
        int32 _ReplicatedObjects = 0;
        int32 _Dependents = 0;
    };

    CKSNAPSHOT_API auto
    Get_HostedRows(
        const TArray<FCk_Snapshot_V3_EntityEntry>& InEntities,
        const TSet<uint32>& InChannelRows) -> FHostedRows;

    // Channel index per dependent's saved id, heaviest dependent first, each to the lightest channel. A channel at
    // InMaxDependentsPerChannel (0: unlimited) is passed over while another has room. Empty only without channels.
    CKSNAPSHOT_API auto
    Get_Packing(
        TArray<FDependent> InDependents,
        TArray<FChannelLoad>& InOutChannels,
        int32 InMaxDependentsPerChannel) -> TMap<uint32, int32>;
}

// --------------------------------------------------------------------------------------------------------------------
