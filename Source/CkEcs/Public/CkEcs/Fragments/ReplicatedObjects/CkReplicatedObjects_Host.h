#pragma once

#include "CkCore/Macros/CkMacros.h"

#include <UObject/Interface.h>

#include "CkReplicatedObjects_Host.generated.h"

// --------------------------------------------------------------------------------------------------------------------

// For an Actor that needs to know how many replicated objects are registered on it: the engine keeps that list private.
// Host only, called right after the engine registry changed.
UINTERFACE(meta = (CannotImplementInterfaceInBlueprint))
class CKECS_API UCk_ReplicatedObjectHost_Interface : public UInterface { GENERATED_BODY() };
class CKECS_API ICk_ReplicatedObjectHost_Interface
{
    GENERATED_BODY()

public:
    virtual auto
    OnReplicatedObjectRegistered() -> void = 0;

    virtual auto
    OnReplicatedObjectUnregistered() -> void = 0;
};

// --------------------------------------------------------------------------------------------------------------------
