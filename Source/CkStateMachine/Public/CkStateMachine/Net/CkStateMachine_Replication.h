#pragma once

#include "CkStateMachine/StateMachine/CkStateMachine_Fragment_Data.h"

#include "CkStateMachine/Net/CkStateMachine_NetContext.h"

// --------------------------------------------------------------------------------------------------------------------

namespace ck::statemachine
{
    // Appends to a root's WithHistory ring. Over RingSize, evicts the oldest event that is not the newest at its
    // address, so a machine that builds its copy late always finds where every sub-SM stands.
    CKSTATEMACHINE_API auto
    Request_AppendToHistory(
        TArray<FCk_Sm_TransitionEvent>& InHistory,
        const FCk_Sm_TransitionEvent& InEvent) -> void;

    // Stashes the events the root's ring already holds for a sub-SM this machine just built. They arrived before it
    // existed, and nothing sends them again until the root's next change. No-op unless this machine only observes.
    auto
    Request_StashRelayedHistory(
        const FCk_Handle_StateMachine& InSubSm) -> void;
}

// --------------------------------------------------------------------------------------------------------------------
