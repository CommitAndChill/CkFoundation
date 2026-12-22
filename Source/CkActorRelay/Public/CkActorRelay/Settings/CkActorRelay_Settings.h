#pragma once

#include "CkCore/Macros/CkMacros.h"
#include "CkCore/Format/CkFormat.h"

#include "CkSettings/ProjectSettings/CkProjectSettings.h"

#include "CkActorRelay_Settings.generated.h"

// --------------------------------------------------------------------------------------------------------------------

UCLASS(meta = (DisplayName = "Actor Relay"))
class CKACTORRELAY_API UCk_ActorRelay_ProjectSettings_UE : public UCk_Plugin_ProjectSettings_UE
{
    GENERATED_BODY()

public:
    CK_GENERATED_BODY(UCk_ActorRelay_ProjectSettings_UE);

private:
    UPROPERTY(Config, EditDefaultsOnly, Category = "Execution",
        meta = (AllowPrivateAccess = true,
            ToolTip = "How long to wait (in seconds) before warning about pending channel requests that couldn't be fulfilled due to missing channels"))
    float _PendingChannelTimeoutSeconds = 10.0f;

    UPROPERTY(Config, EditDefaultsOnly, Category = "Generic Relay",
        meta = (AllowPrivateAccess = true, ClampMin = "1", ClampMax = "200",
            ToolTip = "Number of server-owned relay channels spawned for the generic ActorRelay group. Higher values distribute entity load across more actors at the cost of more replicated actors."))
    int32 _GenericChannelCount = 30;

    UPROPERTY(Config, EditDefaultsOnly, Category = "Generic Relay",
        meta = (AllowPrivateAccess = true, ClampMin = "0",
            ToolTip = "Target number of replicated objects per generic relay channel. The pool adds a channel when every channel has reached it. A target, not a hard limit: what a channel already hosts can grow past it, and so can every channel once the pool is at its channel count. 0 disables it."))
    int32 _GenericMaxReplicatedObjectsPerChannel = 256;

    UPROPERTY(Config, EditDefaultsOnly, Category = "Execution",
        meta = (AllowPrivateAccess = true, ClampMin = "1", ClampMax = "200",
            ToolTip = "Number of relay channels each pool spawns 'warm' (eagerly). Pools grow lazily toward the group's channel-count cap as channels saturate (only for groups with an entity capacity or a replicated-object budget). Keeping this small avoids a large replicated-actor burst when a client joins."))
    int32 _WarmChannelCount = 2;

    UPROPERTY(Config, EditDefaultsOnly, Category = "Execution",
        meta = (AllowPrivateAccess = true, ClampMin = "0",
            ToolTip = "Warn when one relay channel hosts this many replicated objects. A channel and everything on it is one Iris root object with a fixed send limit; a client that joins past that limit is dropped. 0 disables the warning."))
    int32 _ReplicatedObjectWarningThreshold = 2000;

public:
    CK_PROPERTY_GET(_PendingChannelTimeoutSeconds);
    CK_PROPERTY_GET(_GenericChannelCount);
    CK_PROPERTY_GET(_GenericMaxReplicatedObjectsPerChannel);
    CK_PROPERTY_GET(_WarmChannelCount);
    CK_PROPERTY_GET(_ReplicatedObjectWarningThreshold);
};

// --------------------------------------------------------------------------------------------------------------------

UCLASS()
class CKACTORRELAY_API UCk_Utils_ActorRelay_Settings_UE : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    CK_GENERATED_BODY(UCk_Utils_ActorRelay_Settings_UE);

public:
    UFUNCTION(BlueprintPure,
              Category = "Ck|Utils|ActorRelay|Settings")
    static float
    Get_PendingChannelTimeoutSeconds();

    UFUNCTION(BlueprintPure,
              Category = "Ck|Utils|ActorRelay|Settings")
    static int32
    Get_GenericChannelCount();

    UFUNCTION(BlueprintPure,
              Category = "Ck|Utils|ActorRelay|Settings")
    static int32
    Get_GenericMaxReplicatedObjectsPerChannel();

    UFUNCTION(BlueprintPure,
              Category = "Ck|Utils|ActorRelay|Settings")
    static int32
    Get_WarmChannelCount();

    UFUNCTION(BlueprintPure,
              Category = "Ck|Utils|ActorRelay|Settings")
    static int32
    Get_ReplicatedObjectWarningThreshold();
};

// --------------------------------------------------------------------------------------------------------------------
