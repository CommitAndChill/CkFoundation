#pragma once

#include "CkEcs/Handle/CkHandle.h"
#include "Delegates/Delegate.h"
#include "Templates/Function.h"

struct FCk_Snapshot_ArchiveVersions;
struct FCk_Snapshot_V3_Tables;
struct FInstancedStruct;

namespace ck::snapshot
{
    // Native, load-local migrations. Inspect immutable saved identities once. A fixup can
    // normalize selected spawn arguments before construction or associate saved evidence
    // with mapped entities before hydration. Never retain a reference to the tables/map.
    // Gameplay mutations still belong after successful load completion.
    struct FLoadFixups
    {
        TMap<uint32, TFunction<void(FInstancedStruct&)>> BeforeSpawn;
        TArray<TFunction<void(const TMap<uint32, FCk_Handle>&)>> AfterRebuild;
    };

    DECLARE_MULTICAST_DELEGATE_ThreeParams(FPrepareLoadFixups,
        const FCk_Snapshot_V3_Tables&, const TSharedPtr<const FCk_Snapshot_ArchiveVersions>&, FLoadFixups&);

    CKSNAPSHOT_API auto OnPrepareLoadFixups() -> FPrepareLoadFixups&;
}
