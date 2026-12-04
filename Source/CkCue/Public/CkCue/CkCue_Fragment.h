#pragma once

#include "CkCore/Macros/CkMacros.h"
#include "CkRecord/Record/CkRecord_Utils.h"

#include <GameplayTagContainer.h>
#include <StructUtils/InstancedStruct.h>

// --------------------------------------------------------------------------------------------------------------------

class UCk_Utils_Cue_UE;

// --------------------------------------------------------------------------------------------------------------------

namespace ck
{
    CK_DEFINE_RECORD_OF_ENTITIES_AND_UTILS_TRANSIENT(ActiveCues_Utils, FFragment_RecordOfActiveCues, FCk_Handle);

    // --------------------------------------------------------------------------------------------------------------------

    struct FCue_PendingExecution
    {
        FGameplayTag _CueName;
        TWeakObjectPtr<UClass> _CueClass;
        FInstancedStruct _SpawnParams;
        bool _AuthenticatedPlayerOwner = false;
        uint64 _ArrivalIndex = 0;
    };

    struct FFragment_Cue_PendingOwnerConstruction
    {
    public:
        CK_GENERATED_BODY(FFragment_Cue_PendingOwnerConstruction);

    public:
        TArray<FCue_PendingExecution> _Cues;
        double _SecondsWaited = 0.0;
    };
}
