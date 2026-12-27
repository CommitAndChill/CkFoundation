#pragma once

#include "CkActorRelay_Fragment_Data.h"
#include "CkActorRelay_Actor.h"

#include "CkCore/Subsystems/GameWorldSubsytem/CkGameWorldSubsystem.h"

#include <GameFramework/GameModeBase.h>

#include "CkActorRelay_GroupSubsystem.generated.h"

// --------------------------------------------------------------------------------------------------------------------

UCLASS(Abstract)
class CKACTORRELAY_API UCk_ActorRelay_Group_Subsystem_Base_UE : public UCk_Game_WorldSubsystem_Base_UE
{
    GENERATED_BODY()

public:
    CK_GENERATED_BODY(UCk_ActorRelay_Group_Subsystem_Base_UE);

    friend class ACk_ActorRelay_UE;
    friend class UCk_Utils_PendingActorRelay_UE;
    friend class UCk_ActorRelay_Subsystem_UE;

public:
    auto Initialize(FSubsystemCollectionBase& InCollection) -> void override;
    auto Deinitialize() -> void override;
    auto OnWorldBeginPlay(UWorld& InWorld) -> void override;

    // --------------------------------------------------------------------------------------------------------------------

public:
    virtual auto Get_GroupTag() const -> FGameplayTag
    CK_PURE_VIRTUAL(UCk_ActorRelay_Group_Subsystem_Base_UE::Get_GroupTag, return {});

    virtual auto Get_ActorClass() const -> TSubclassOf<ACk_ActorRelay_UE>
    CK_PURE_VIRTUAL(UCk_ActorRelay_Group_Subsystem_Base_UE::Get_ActorClass, return {});

    virtual auto
    Get_OwnershipPolicy() const -> ECk_ActorRelay_OwnershipPolicy;

    virtual auto
    Get_ChannelCount() const -> int32;

    virtual auto
    Get_PreferredWarmChannelCount() const -> int32;

    virtual auto
    Get_MaxEntitiesPerChannel() const -> int32;

    // Target size of a channel in replicated objects (ACk_ActorRelay_UE::Get_ReplicatedObjectCount); 0 is unlimited.
    // Steers selection and growth, never refuses an acquire.
    virtual auto
    Get_MaxReplicatedObjectsPerChannel() const -> int32;

    // Whether an acquire resolves to the channel with the fewest entities, instead of staying pending, once the pool is
    // at Get_ChannelCount() and every channel is at Get_MaxEntitiesPerChannel().
    virtual auto
    Get_AllowsOverflowWhenPoolIsFull() const -> bool;

    virtual auto
    Get_SelectionAlgorithm() const -> ECk_ActorRelay_SelectionAlgorithm;

    virtual auto
    Get_DisconnectPolicy() const -> ECk_ActorRelay_DisconnectPolicy;

    // --------------------------------------------------------------------------------------------------------------------

public:
    UFUNCTION(BlueprintCallable, Category = "Ck|Utils|ActorRelay",
              DisplayName = "[Ck][ActorRelay] Acquire Channel")
    FCk_Handle_PendingActorRelay
    Request_AcquireChannel();

    UFUNCTION(BlueprintCallable, Category = "Ck|Utils|ActorRelay",
              DisplayName = "[Ck][ActorRelay] Acquire Channel For Player")
    FCk_Handle_PendingActorRelay
    Request_AcquireChannel_ForPlayer(
        APlayerState* InPlayerState);

    UFUNCTION(BlueprintCallable, Category = "Ck|Utils|ActorRelay",
              DisplayName = "[Ck][ActorRelay] Acquire Any Channel")
    FCk_Handle_PendingActorRelay
    Request_AcquireAnyChannel();

    UFUNCTION(BlueprintPure, Category = "Ck|Utils|ActorRelay",
              DisplayName = "[Ck][ActorRelay] Get Channel Count Active")
    int32
    Get_ChannelCount_Active() const;

public:
    auto DoBroadcastChannelReadyChanged() -> void;

    // Acquires made through Promise_OnAcquired that are still waiting for a channel.
    auto Get_PendingAcquireCount() const -> int32;

    // Synchronous one-shot: resolves a channel right now or returns invalid; the caller retries.
    // For callers that already drive their own retry loop — see CLAUDE.md "Channel pools".
    auto Try_ResolvePending(FCk_Handle_PendingActorRelay& InPending) -> FCk_ActorRelay_ChannelResult;

    // ECS-ready server channels in pool order; read-only: no round-robin advance, no growth.
    auto Get_ServerChannels() const -> TArray<FCk_ActorRelay_ChannelResult>;

    // How many server channels a known load needs, between what the pool has and Get_ChannelCount().
    auto Get_ServerChannelCount_ForLoad(
        int32 InEntities,
        int32 InReplicatedObjects) const -> int32;

    // Spawns the missing server channels at once, up to Get_ChannelCount(). For a caller that knows its load up front
    // (the snapshot loader); acquires grow the pool one channel at a time.
    auto Request_EnsureServerChannels(
        int32 InChannelCount) -> void;

    // --------------------------------------------------------------------------------------------------------------------

private:
    struct FPendingAcquire
    {
        ECk_ActorRelay_AcquireKind Kind = ECk_ActorRelay_AcquireKind::Server;
        TWeakObjectPtr<APlayerState> PlayerState;
        TFunction<void(FCk_ActorRelay_ChannelResult)> Callback;
        // Unset for a callback that cannot go away.
        TFunction<bool()> IsListenerAlive;
    };

private:
    auto DoTryResolve(FCk_Handle_PendingActorRelay& InPending) -> FCk_ActorRelay_ChannelResult;

    // Runs the callback now if a channel resolves, otherwise queues it. Acquires resolve in the order they were made,
    // per kind and player. See CLAUDE.md "Channel pools".
    auto DoPromise_OnAcquired(
        FCk_Handle_PendingActorRelay& InPending,
        TFunction<void(FCk_ActorRelay_ChannelResult)> InCallback,
        TFunction<bool()> InIsListenerAlive) -> void;

    auto DoResolve_PendingAcquires() -> void;

    auto DoGet_HasEarlierPendingAcquire(
        ECk_ActorRelay_AcquireKind InKind,
        const TWeakObjectPtr<APlayerState>& InPlayerState,
        int32 InBeforeIndex) const -> bool;

    // Returns false when the channel cannot be filed yet (PlayerOwned group whose Owner
    // PlayerState has not resolved on this machine) — callers must retry.
    auto DoRegisterChannelActor(ACk_ActorRelay_UE* InChannelActor) -> bool;

    auto DoSpawnAndRegister_Channel(
        const TFunction<void(ACk_ActorRelay_UE*)>& InPreFinishSpawnFunc = nullptr) -> ACk_ActorRelay_UE*;

    // Per-pool warm (eager) spawn count: Get_PreferredWarmChannelCount() clamped to this group's
    // Get_ChannelCount() cap, floored at 1 (an empty pool can never resolve or grow).
    auto Get_WarmChannelCount() const -> int32;

    auto DoSpawnChannels() -> void;
    auto DoSpawnChannels_Server() -> void;

    auto DoEnsurePool_ForPlayer(APlayerController* InPlayerController) -> void;
    auto DoDestroyChannels_ForPlayer(APlayerState* InPlayerState) -> void;
    auto DoDestroyChannels(const TArray<TObjectPtr<ACk_ActorRelay_UE>>& InChannels) -> void;

    auto DoReconcile_PlayerPools() -> void;
    auto DoPrune_DeadPlayerPools() -> void;

    // Selects, and when every ready channel is full grows the pool and applies the group's over-the-limit rules.
    auto DoAcquireChannel_FromPool(
        TArray<TObjectPtr<ACk_ActorRelay_UE>>& InPool,
        int32& InOutRoundRobinIndex,
        APlayerState* InOwnerPlayerState) -> FCk_ActorRelay_ChannelResult;

    auto DoSelectChannel_FromPool(
        TArray<TObjectPtr<ACk_ActorRelay_UE>>& InPool,
        int32& InOutRoundRobinIndex) const -> FCk_ActorRelay_ChannelResult;

    auto DoSelectChannel_OverLimit(
        const TArray<TObjectPtr<ACk_ActorRelay_UE>>& InPool) -> FCk_ActorRelay_ChannelResult;

    // At or over either limit: Get_MaxEntitiesPerChannel() or Get_MaxReplicatedObjectsPerChannel().
    auto DoGet_IsChannelFull(
        ACk_ActorRelay_UE* InChannelActor) const -> bool;

    // Server-side, grow-to-cap by one channel; no-op for groups with neither an entity capacity nor a
    // replicated-object budget. Policy: CLAUDE.md "Channel pools".
    auto DoMaybeGrowPool(
        TArray<TObjectPtr<ACk_ActorRelay_UE>>& InPool,
        APlayerState* InOwnerPlayerState) -> void;

    auto DoGet_EntityCountOnChannel(
        ACk_ActorRelay_UE* InChannelActor) const -> int32;

private:
    auto OnPostLoadMapWithWorld(UWorld* InWorld) -> void;
    auto OnPostLoginEvent(AGameModeBase* InGameMode, APlayerController* InNewPlayer) -> void;
    auto OnPlayerLogout(AGameModeBase* InGameMode, AController* InController) -> void;

private:
    UPROPERTY(Transient)
    TArray<TObjectPtr<ACk_ActorRelay_UE>> _ServerChannels;
    int32 _ServerRoundRobinIndex = 0;

    TMap<TWeakObjectPtr<APlayerState>, TArray<TObjectPtr<ACk_ActorRelay_UE>>> _PlayerChannels;
    TMap<TWeakObjectPtr<APlayerState>, int32> _PlayerRoundRobinIndices;

    bool _HasReportedOverBudgetAtCap = false;
    bool _HasReportedOverflow = false;

private:
    FDelegateHandle _PostLoadMapWithWorldDelegateHandle;
    FDelegateHandle _PostLoginEventDelegateHandle;
    FDelegateHandle _LogoutEventDelegateHandle;

private:
    TArray<FPendingAcquire> _PendingAcquires;
    // While resolving: the entry under way. Everything before it could not resolve in this pass.
    int32 _ResolveCursor = 0;
    bool _IsResolvingPendingAcquires = false;
    bool _NeedsAnotherResolvePass = false;
};

// --------------------------------------------------------------------------------------------------------------------
