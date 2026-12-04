#pragma once

#include "CkCue/CkCue_Fragment.h"

#include "CkEcs/EntityLifetime/CkEntityLifetime_Fragment.h"
#include "CkEcs/Net/EntityReplicationDriver/CkEntityReplicationDriver_Fragment.h"
#include "CkEcs/Processor/CkProcessor.h"
#include "CkEcs/Scheduler/CkProcessorGroups.h"

// --------------------------------------------------------------------------------------------------------------------

namespace ck
{
    // Runs released cues outside the view: a cue's script may park another cue.
    class CKCUE_API FProcessor_Cue_ExecutePendingOwnerConstruction : public ck_exp::TProcessor<
        FProcessor_Cue_ExecutePendingOwnerConstruction,
        FCk_Handle,
        TReadOnly<FFragment_Cue_PendingOwnerConstruction>,
        TExclude<FTag_EntityReplicationDriver_AwaitingConstruction>,
        CK_IGNORE_PENDING_KILL>
    {
    public:
        using Group = FGroup_Gameplay;
        static constexpr auto NetModeRequirement = ECk_ProcessorNetModeRequirement::ClientOnly;

    public:
        using TProcessor::TProcessor;

    public:
        auto
        DoTick(
            TimeType InDeltaT) -> void;

        auto
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InOwner,
            const FFragment_Cue_PendingOwnerConstruction& InPending)
            -> void;

    private:
        TArray<HandleType> _Collected;
    };

    // --------------------------------------------------------------------------------------------------------------------

    class CKCUE_API FProcessor_Cue_ExpirePendingOwnerConstruction : public ck_exp::TProcessor<
        FProcessor_Cue_ExpirePendingOwnerConstruction,
        FCk_Handle,
        TReadWrite<FFragment_Cue_PendingOwnerConstruction>,
        FTag_EntityReplicationDriver_AwaitingConstruction,
        CK_IGNORE_PENDING_KILL>
    {
    public:
        using Group = FGroup_Gameplay;
        static constexpr auto NetModeRequirement = ECk_ProcessorNetModeRequirement::ClientOnly;

    public:
        using TProcessor::TProcessor;

    public:
        static auto
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InOwner,
            FFragment_Cue_PendingOwnerConstruction& InPending)
            -> void;
    };

    // --------------------------------------------------------------------------------------------------------------------

    class CKCUE_API FProcessor_Cue_DropPendingOwnerConstruction : public ck_exp::TProcessor<
        FProcessor_Cue_DropPendingOwnerConstruction,
        FCk_Handle,
        TReadOnly<FFragment_Cue_PendingOwnerConstruction>,
        CK_IF_END_PLAY>
    {
    public:
        using Group = FGroup_EndPlay;
        static constexpr auto NetModeRequirement = ECk_ProcessorNetModeRequirement::ClientOnly;

    public:
        using TProcessor::TProcessor;

    public:
        static auto
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InOwner,
            const FFragment_Cue_PendingOwnerConstruction& InPending)
            -> void;
    };
}
