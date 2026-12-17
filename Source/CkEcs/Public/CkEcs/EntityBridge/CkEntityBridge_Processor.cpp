#include "CkEntityBridge_Processor.h"

#include "CkEcs/CkEcsLog.h"
#include "CkEcs/EntityLifetime/CkEntityLifetime_Utils.h"
#include "CkEcs/Scheduler/CkProcessorRegistration.h"
#include "CkEcs/Subsystem/CkEcsWorld_Subsystem.h"

#include <Engine/World.h>

// --------------------------------------------------------------------------------------------------------------------

CK_REGISTER_PROCESSOR(ck::FProcessor_EntityBridge_Destroy);

// --------------------------------------------------------------------------------------------------------------------

namespace ck
{
    auto
        FProcessor_EntityBridge_Destroy::
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            const FFragment_EntityBridge& InEntityBridge)
            -> void
    {
        const auto& BridgedActor = InEntityBridge.Get_Actor().Get();

        if (ck::Is_NOT_Valid(BridgedActor))
        { return; }

        if (const auto* World = UCk_Utils_EntityLifetime_UE::Get_WorldForEntity(InHandle);
            ck::IsValid(World))
        {
            if (const auto* EcsWorld = World->GetSubsystem<UCk_EcsWorld_Subsystem_UE>();
                ck::IsValid(EcsWorld) && EcsWorld->Get_LoadHold() == ECk_EcsWorld_LoadHold::Teardown)
            {
                ecs::VeryVerbose(TEXT("Leaving Actor [{}] bridged to Entity [{}] to its world, which is tearing down"),
                    BridgedActor, InHandle);
                return;
            }
        }

        ecs::VeryVerbose(TEXT("Destroying Actor [{}] bridged to Entity [{}]"), BridgedActor, InHandle);

        BridgedActor->Destroy();
    }
}

// --------------------------------------------------------------------------------------------------------------------
