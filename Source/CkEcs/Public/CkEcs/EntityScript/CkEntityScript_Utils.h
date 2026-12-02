#pragma once
#include "CkEcs/EntityLifetime/CkEntityLifetime_Fragment_Data.h"


#include "CkEntityScript_Fragment.h"

#include "CkEcs/Handle/CkHandle.h"
#include "CkEcs/Request/CkRequest_Completion.h"

#include "CkCore/Macros/CkMacros.h"

#include "CkEntityScript_Utils.generated.h"

// --------------------------------------------------------------------------------------------------------------------

class UCk_EntityScript_UE;
class UWorld;

// --------------------------------------------------------------------------------------------------------------------

UCLASS(NotBlueprintable, Meta = (ScriptMixin = "FCk_Handle_EntityScript"))
class CKECS_API UCk_Utils_EntityScript_UE : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    CK_GENERATED_BODY(UCk_Utils_EntityScript_UE);
    CK_DEFINE_CPP_CASTCHECKED_TYPESAFE(FCk_Handle_EntityScript);

public:
    UFUNCTION(BlueprintPure,
              Category = "Ck|Utils|EntityScript",
              DisplayName="[Ck][EntityScript] Has Feature")
    static bool
    Has(
        const FCk_Handle& InHandle);

private:
    static auto
    DoAdd(
        FCk_Handle& InScriptEntity,
        const TWeakObjectPtr<UCk_EntityScript_UE>& InEntityScriptClassArchetype,
        const FInstancedStruct& InSpawnParams,
        const FCk_EntityScript_PostConstruction_Func& InOptionalFunc,
        const FCk_Delegate_Request_OnCompleted& InDelegate,
        UCk_EntityBridge_ActorComponent_UE* InBridge) -> FCk_Handle_PendingEntityScript;

    UFUNCTION(BlueprintCallable,
        Category = "Ck|Utils|EntityScript",
        DisplayName="[Ck][EntityScript] Cast",
        meta = (ExpandEnumAsExecs = "OutResult"))
    static FCk_Handle_EntityScript
    DoCast(
        UPARAM(ref) FCk_Handle& InHandle,
        ECk_SucceededFailed& OutResult);

    UFUNCTION(BlueprintPure,
        Category = "Ck|Utils|EntityScript",
        DisplayName="[Ck][EntityScript] Handle -> EntityScript Handle",
        meta = (CompactNodeTitle = "<AsEntityScript>", BlueprintAutocast))
    static FCk_Handle_EntityScript
    DoCastChecked(
        FCk_Handle InHandle);

    UFUNCTION(BlueprintPure,
        Category = "Ck|Utils|EntityScript",
        DisplayName = "[Ck][EntityScript] Get Invalid Handle",
        meta = (CompactNodeTitle = "INVALID_EntityScriptHandle", Keywords = "make"))
    static FCk_Handle_EntityScript
    Get_InvalidHandle() { return {}; };

public:
    UFUNCTION(BlueprintPure,
              Category = "Ck|Utils|EntityScript",
              DisplayName="[Ck][EntityScript] Get_ScriptClass")
    static TSubclassOf<UCk_EntityScript_UE>
    Get_ScriptClass(
        const FCk_Handle_EntityScript& InHandle);

    // The reverse of UCk_EntityScript_UE::DoGet_ScriptEntity, or nullptr when the entity has no live script.
    // Re-fetch rather than cache: after the entity ends play a pooled script may be re-issued to another entity.
    UFUNCTION(BlueprintPure,
              Category = "Ck|Utils|EntityScript",
              DisplayName="[Ck][EntityScript] TryGet_EntityScript")
    static UCk_EntityScript_UE*
    TryGet_EntityScript(
        const FCk_Handle& InHandle);

public:
    // Hidden in the editor through the DefaultCkFoundation.ini Config file (see: BlueprintEditor.Menu section)
    // The completion delegate reports that the spawn REQUEST was drained, not that construction finished —
    // a script returning ECk_EntityScript_ConstructionFlow::Continue still completes with Succeeded.
    // Promise_OnConstructed on the returned pending handle remains the construction-finished channel.
    UFUNCTION(BlueprintCallable,
        Category = "Ck|Utils|EntityScript|Private",
        DisplayName="[CK][EntityScript] Request SpawnEntity",
        meta = (AutoCreateRefTerm = "InDelegate"))
    static FCk_Handle_PendingEntityScript
    Request_SpawnEntity(
        UPARAM(ref) FCk_Handle& InLifetimeOwner,
        TSubclassOf<UCk_EntityScript_UE> InEntityScriptClass,
        FInstancedStruct InSpawnParams,
        const FCk_Delegate_Request_OnCompleted& InDelegate);

    // Request_SpawnEntity for world-bootstrap sites that re-create IDENTITY-BEARING content: the spawned
    // entity carries (or acquires during construction) a SaveKey or adopt-label, so during a CkSnapshot load
    // the loader ADOPTS it instead of respawning it — this variant passes the load-gate spawn suppression.
    // Identical to Request_SpawnEntity when no load is active. Census/count-driven population spawns must
    // never use it; they are the doubling class the suppression exists to stop.
    UFUNCTION(BlueprintCallable,
        Category = "Ck|Utils|EntityScript",
        DisplayName="[CK][EntityScript] Request SpawnEntity (Load Rendezvous)",
        meta = (AutoCreateRefTerm = "InDelegate"))
    static FCk_Handle_PendingEntityScript
    Request_SpawnEntity_LoadRendezvous(
        UPARAM(ref) FCk_Handle& InLifetimeOwner,
        TSubclassOf<UCk_EntityScript_UE> InEntityScriptClass,
        FInstancedStruct InSpawnParams,
        const FCk_Delegate_Request_OnCompleted& InDelegate);

    // Hidden in the editor through the DefaultCkFoundation.ini Config file (see: BlueprintEditor.Menu section)
    // Completion semantics: see Request_SpawnEntity.
    UFUNCTION(BlueprintCallable,
        Category = "Ck|Utils|EntityScript|Private",
        DisplayName="[CK][EntityScript] Request SpawnEntity (Archetype)",
        meta = (AutoCreateRefTerm = "InDelegate"))
    static FCk_Handle_PendingEntityScript
    Request_SpawnEntity_Archetype(
        UPARAM(ref) FCk_Handle& InLifetimeOwner,
        UCk_EntityScript_UE* InEntityScriptClassArchetype,
        FInstancedStruct InSpawnParams,
        const FCk_Delegate_Request_OnCompleted& InDelegate);

    UFUNCTION(BlueprintPure,
              Category = "Ck|Utils|EntityScript",
              DisplayName="[Ck][EntityScript] Try Get Entity With EntityScript In Ownership Chain")
    static FCk_Handle
    TryGet_Entity_EntityScript_InOwnershipChain(
        const FCk_Handle& InHandle);

public:
    static auto
    Add(
        FCk_Handle& InScriptEntity,
        const TSubclassOf<UCk_EntityScript_UE>& InEntityScriptClass,
        const FInstancedStruct& InSpawnParams,
        const FCk_EntityScript_PostConstruction_Func& InOptionalFunc = nullptr,
        const FCk_Delegate_Request_OnCompleted& InDelegate = {}) -> FCk_Handle_PendingEntityScript;

    static auto
    Add(
        FCk_Handle& InScriptEntity,
        const TWeakObjectPtr<UCk_EntityScript_UE>& InEntityScriptClassArchetype,
        const FInstancedStruct& InSpawnParams,
        const FCk_EntityScript_PostConstruction_Func& InOptionalFunc = nullptr,
        const FCk_Delegate_Request_OnCompleted& InDelegate = {}) -> FCk_Handle_PendingEntityScript;

    // Actor-bound spawn. Called only by UCk_EntityBridge_ActorComponent_UE (authority / local) and by the
    // replication driver (client replica). InScriptEntity must already carry FFragment_Net_Params.
    static auto
    Add_ForBridge(
        FCk_Handle& InScriptEntity,
        const TWeakObjectPtr<UCk_EntityScript_UE>& InEntityScriptClassArchetype,
        const FInstancedStruct& InSpawnParams,
        UCk_EntityBridge_ActorComponent_UE* InBridge,
        const FCk_EntityScript_PostConstruction_Func& InOptionalFunc) -> FCk_Handle_PendingEntityScript;

    static auto
    TryInjectEntityScriptSpawnParams(
        UCk_EntityScript_UE* InEntityScript,
        const FInstancedStruct& InSpawnParams) -> void;

#if WITH_EDITOR
    // The members of a replicating, per-entity archetype that differ from its class default and that its spawn params do
    // not carry: a client rebuilds the script from the class default plus those params, so these values are host-only.
    // A member marked meta = (CkNotSpawnParam) is host-only by design and never listed.
    static auto
    Get_NonCarriedInstanceEdits(
        const UCk_EntityScript_UE* InArchetype) -> TArray<FString>;

    static auto
    Get_NonCarriedInstanceEditsReport(
        const UCk_EntityScript_UE* InArchetype,
        const TArray<FString>& InMemberNames) -> FString;
#endif

    // Establishes entity-script replication for an already-constructed, driver-bearing entity on the authority:
    // resolves the owning driver, accounts for a just-created owner's dependent count, calls Request_Replicate and
    // marks it to fire OnDependentsReplicationComplete. Caller must ensure InHandle already has a driver fragment.
    static auto
    Request_ReplicateEntityScript(
        FCk_Handle& InHandle,
        const FCk_Handle& InReplicatedOwner,
        UCk_EntityScript_UE* InEntityScript,
        const FInstancedStruct& InSpawnParams,
        const TOptional<FCk_Handle>& InContextOwnerOverride = {}) -> void;
};

// --------------------------------------------------------------------------------------------------------------------

UCLASS(NotBlueprintable, Meta = (ScriptMixin = "FCk_Handle_PendingEntityScript"))
class CKECS_API UCk_Utils_PendingEntityScript_UE : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    CK_GENERATED_BODY(UCk_Utils_PendingEntityScript_UE);

public:
    UFUNCTION(BlueprintCallable,
              Category = "Ck|Utils|EntityScript",
              DisplayName = "[Ck][EntityScript] Promise/Future OnConstructed",
              meta = (Keywords = "bind, wait, when, finish"))
    static void
    Promise_OnConstructed(
        UPARAM(ref) FCk_Handle_PendingEntityScript& InPendingEntityScript,
        const FCk_Delegate_EntityScript_Constructed& InDelegate);

    // Inside an OnConstructed callback: the pending handle Request_SpawnEntity returned for this entity. On a client
    // that is the pending entity the replicated one matched, a different entity; elsewhere it is the entity itself.
    UFUNCTION(BlueprintPure,
              Category = "Ck|Utils|EntityScript",
              DisplayName = "[Ck][EntityScript] Get Pending Handle For Constructed")
    static FCk_Handle_PendingEntityScript
    Get_PendingHandle_ForConstructed(
        const FCk_Handle_EntityScript& InConstructed);

    UFUNCTION(BlueprintPure,
              DisplayName = "[Ck][EntityScript] Get Is Valid (Pending Entity Script)",
              Category = "Ck|Utils|EntityScript",
              meta = (CompactNodeTitle = "IsValid"))
    static bool
    Get_IsValid(
        const FCk_Handle_PendingEntityScript& InHandle);

    UFUNCTION(BlueprintCallable,
              DisplayName = "[Ck][EntityScript] Request Destroy Pending Entity Script",
              Category = "Ck|Utils|EntityScript")
    static void
    Request_DestroyEntity(
        UPARAM(ref) FCk_Handle_PendingEntityScript& InHandle,
        ECk_EntityLifetime_DestructionBehavior InDestructionBehavior = ECk_EntityLifetime_DestructionBehavior::ForceDestroy);
};

// --------------------------------------------------------------------------------------------------------------------