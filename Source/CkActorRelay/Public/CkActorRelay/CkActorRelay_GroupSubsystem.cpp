#include "CkActorRelay_GroupSubsystem.h"

#include "CkActorRelay_Subsystem.h"

#include "CkActorRelay/CkActorRelay_Log.h"
#include "CkActorRelay/Settings/CkActorRelay_Settings.h"

#include "CkCore/Actor/CkActor_Utils.h"
#include "CkCore/Algorithms/CkAlgorithms.h"
#include "CkCore/Debug/CkDebug_Utils.h"
#include "CkCore/Math/Arithmetic/CkArithmetic_Utils.h"

#include "CkEcs/EntityLifetime/CkEntityLifetime_Utils.h"
#include "CkEcs/EntityBridge/CkEntityBridge_Utils.h"

#include <GameFramework/PlayerState.h>

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_OwnershipPolicy() const
    -> ECk_ActorRelay_OwnershipPolicy
{
    return ECk_ActorRelay_OwnershipPolicy::PlayerOwned;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_ChannelCount() const
    -> int32
{
    return 1;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_PreferredWarmChannelCount() const
    -> int32
{
    return UCk_Utils_ActorRelay_Settings_UE::Get_WarmChannelCount();
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_MaxEntitiesPerChannel() const
    -> int32
{
    return 0;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_MaxReplicatedObjectsPerChannel() const
    -> int32
{
    return 0;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_AllowsOverflowWhenPoolIsFull() const
    -> bool
{
    return false;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_SelectionAlgorithm() const
    -> ECk_ActorRelay_SelectionAlgorithm
{
    return ECk_ActorRelay_SelectionAlgorithm::RoundRobin;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_DisconnectPolicy() const
    -> ECk_ActorRelay_DisconnectPolicy
{
    return ECk_ActorRelay_DisconnectPolicy::DestroyChannels;
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Initialize(
        FSubsystemCollectionBase& InCollection)
    -> void
{
    Super::Initialize(InCollection);

    InCollection.InitializeDependency<UCk_ActorRelay_Subsystem_UE>();

    auto RelaySubsystem = GetWorld()->GetSubsystem<UCk_ActorRelay_Subsystem_UE>();

    CK_ENSURE_IF_NOT(ck::IsValid(RelaySubsystem),
        TEXT("UCk_ActorRelay_Subsystem_UE is not available during group subsystem initialization"))
    { return; }

    RelaySubsystem->DoRegisterGroup(this);

    if (GetWorld()->IsNetMode(NM_Client))
    { return; }

    _PostLoadMapWithWorldDelegateHandle = FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(
        this, &UCk_ActorRelay_Group_Subsystem_Base_UE::OnPostLoadMapWithWorld);

    _PostLoginEventDelegateHandle = FGameModeEvents::GameModePostLoginEvent.AddUObject(
        this, &UCk_ActorRelay_Group_Subsystem_Base_UE::OnPostLoginEvent);

    _LogoutEventDelegateHandle = FGameModeEvents::GameModeLogoutEvent.AddUObject(
        this, &UCk_ActorRelay_Group_Subsystem_Base_UE::OnPlayerLogout);

    // Spawning is deferred to OnWorldBeginPlay — replicated actors spawned before HasBegunPlay()
    // become bNetStartup and break on clients (CLAUDE.md "Channel pools"). A subsystem created
    // mid-game misses that callback entirely, so an already-begun-play world spawns right here.
    if (GetWorld()->HasBegunPlay())
    {
        DoSpawnChannels();
    }
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    OnWorldBeginPlay(
        UWorld& InWorld)
    -> void
{
    Super::OnWorldBeginPlay(InWorld);

    if (InWorld.IsNetMode(NM_Client))
    { return; }

    DoSpawnChannels();
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoSpawnChannels()
    -> void
{
    if (Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned)
    {
        DoSpawnChannels_Server();
    }
    else
    {
        for (auto It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
        {
            DoEnsurePool_ForPlayer(It->Get());
        }
    }
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Deinitialize()
    -> void
{
    Super::Deinitialize();

    FCoreUObjectDelegates::PostLoadMapWithWorld.Remove(_PostLoadMapWithWorldDelegateHandle);
    FGameModeEvents::GameModePostLoginEvent.Remove(_PostLoginEventDelegateHandle);
    FGameModeEvents::GameModeLogoutEvent.Remove(_LogoutEventDelegateHandle);

    if (auto RelaySubsystem = GetWorld()->GetSubsystem<UCk_ActorRelay_Subsystem_UE>();
        ck::IsValid(RelaySubsystem))
    {
        RelaySubsystem->DoUnregisterGroup(this);
    }

    if (NOT _PendingAcquires.IsEmpty())
    {
        ck::actorrelay::Log(TEXT("Dropping [{}] pending channel acquires in group [{}]: the world is going away"),
            _PendingAcquires.Num(), Get_GroupTag());
        _PendingAcquires.Reset();
    }
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Request_AcquireChannel()
    -> FCk_Handle_PendingActorRelay
{
    CK_ENSURE_IF_NOT(Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned,
        TEXT("Request_AcquireChannel() called on a PlayerOwned group [{}]. Use Request_AcquireChannel_ForPlayer() instead."),
        Get_GroupTag())
    { return {}; }

    auto Pending = FCk_Handle_PendingActorRelay{};
    Pending._GroupSubsystem = this;
    Pending._Kind = ECk_ActorRelay_AcquireKind::Server;
    return Pending;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Request_AcquireChannel_ForPlayer(
        APlayerState* InPlayerState)
    -> FCk_Handle_PendingActorRelay
{
    auto Pending = FCk_Handle_PendingActorRelay{};
    Pending._GroupSubsystem = this;

    if (Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned)
    {
        Pending._Kind = ECk_ActorRelay_AcquireKind::Server;
        return Pending;
    }

    CK_ENSURE_IF_NOT(ck::IsValid(InPlayerState),
        TEXT("InPlayerState is invalid when acquiring channel for group [{}]"), Get_GroupTag())
    { return {}; }

    Pending._Kind = ECk_ActorRelay_AcquireKind::ForPlayer;
    Pending._PlayerState = InPlayerState;
    return Pending;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Request_AcquireAnyChannel()
    -> FCk_Handle_PendingActorRelay
{
    auto Pending = FCk_Handle_PendingActorRelay{};
    Pending._GroupSubsystem = this;

    if (Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned)
    {
        Pending._Kind = ECk_ActorRelay_AcquireKind::Server;
        return Pending;
    }

    Pending._Kind = ECk_ActorRelay_AcquireKind::Any;
    return Pending;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoBroadcastChannelReadyChanged()
    -> void
{
    DoResolve_PendingAcquires();
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_PendingAcquireCount() const
    -> int32
{
    return _PendingAcquires.Num();
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoPromise_OnAcquired(
        FCk_Handle_PendingActorRelay& InPending,
        TFunction<void(FCk_ActorRelay_ChannelResult)> InCallback,
        TFunction<bool()> InIsListenerAlive)
    -> void
{
    if (InPending._Resolved)
    {
        ck::actorrelay::Warning(TEXT("Promise_OnAcquired called on an already-resolved pending handle for group [{}]"),
            Get_GroupTag());
        return;
    }

    // An acquire made from a callback takes its parent's place in the queue; any other joins at the end.
    const auto IsNested = _IsResolvingPendingAcquires;

    if (NOT IsNested)
    {
        // A channel resolves up to one ready poll before it announces itself, so earlier acquires may still be queued.
        DoResolve_PendingAcquires();
        _ResolveCursor = _PendingAcquires.Num();
    }

    auto Result = FCk_ActorRelay_ChannelResult{};

    if (NOT DoGet_HasEarlierPendingAcquire(InPending._Kind, InPending._PlayerState, _ResolveCursor))
    {
        // Resolving can grow the pool, and a new channel may announce itself from inside this call.
        const auto ResolvingGuard = TGuardValue<bool>{_IsResolvingPendingAcquires, true};
        Result = DoTryResolve(InPending);
    }

    if (ck::IsValid(Result))
    {
        InPending._Resolved = true;
        InCallback(Result);
    }
    else
    {
        _ResolveCursor = FMath::Min(_ResolveCursor, _PendingAcquires.Num());
        _PendingAcquires.Insert(
            FPendingAcquire{InPending._Kind, InPending._PlayerState, MoveTemp(InCallback), MoveTemp(InIsListenerAlive)},
            _ResolveCursor);
        ++_ResolveCursor;
    }

    if (NOT IsNested && _NeedsAnotherResolvePass)
    { DoResolve_PendingAcquires(); }
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoResolve_PendingAcquires()
    -> void
{
    if (_IsResolvingPendingAcquires)
    {
        _NeedsAnotherResolvePass = true;
        return;
    }

    const auto ResolvingGuard = TGuardValue<bool>{_IsResolvingPendingAcquires, true};

    do
    {
        _NeedsAnotherResolvePass = false;
        _ResolveCursor = 0;

        // A callback may queue an acquire at the cursor, or empty the queue.
        while (_ResolveCursor < _PendingAcquires.Num())
        {
            const auto Kind = _PendingAcquires[_ResolveCursor].Kind;
            const auto PlayerState = _PendingAcquires[_ResolveCursor].PlayerState;

            if (const auto& IsListenerAlive = _PendingAcquires[_ResolveCursor].IsListenerAlive;
                IsListenerAlive && NOT IsListenerAlive())
            {
                _PendingAcquires.RemoveAt(_ResolveCursor);
                continue;
            }

            if (Kind == ECk_ActorRelay_AcquireKind::ForPlayer && ck::Is_NOT_Valid(PlayerState))
            {
                ck::actorrelay::Log(TEXT("Dropping a pending channel acquire in group [{}]: the PlayerState it was "
                    "requested for is gone"), Get_GroupTag());
                _PendingAcquires.RemoveAt(_ResolveCursor);
                continue;
            }

            if (DoGet_HasEarlierPendingAcquire(Kind, PlayerState, _ResolveCursor))
            {
                ++_ResolveCursor;
                continue;
            }

            auto Pending = FCk_Handle_PendingActorRelay{};
            Pending._GroupSubsystem = this;
            Pending._Kind = Kind;
            Pending._PlayerState = PlayerState;

            const auto Result = DoTryResolve(Pending);

            if (ck::Is_NOT_Valid(Result))
            {
                ++_ResolveCursor;
                continue;
            }

            const auto Callback = MoveTemp(_PendingAcquires[_ResolveCursor].Callback);
            _PendingAcquires.RemoveAt(_ResolveCursor);
            Callback(Result);
        }
    }
    while (_NeedsAnotherResolvePass);
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoGet_HasEarlierPendingAcquire(
        ECk_ActorRelay_AcquireKind InKind,
        const TWeakObjectPtr<APlayerState>& InPlayerState,
        int32 InBeforeIndex) const
    -> bool
{
    const auto NumBefore = FMath::Min(InBeforeIndex, _PendingAcquires.Num());

    for (auto Index = 0; Index < NumBefore; ++Index)
    {
        if (_PendingAcquires[Index].Kind == InKind && _PendingAcquires[Index].PlayerState == InPlayerState)
        { return true; }
    }

    return false;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Try_ResolvePending(
        FCk_Handle_PendingActorRelay& InPending)
    -> FCk_ActorRelay_ChannelResult
{
    return DoTryResolve(InPending);
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoTryResolve(
        FCk_Handle_PendingActorRelay& InPending)
    -> FCk_ActorRelay_ChannelResult
{
    switch (InPending._Kind)
    {
        case ECk_ActorRelay_AcquireKind::Server:
        {
            if (_ServerChannels.Num() == 0)
            { return {}; }

            return DoAcquireChannel_FromPool(_ServerChannels, _ServerRoundRobinIndex, nullptr);
        }
        case ECk_ActorRelay_AcquireKind::ForPlayer:
        {
            auto PlayerState = InPending._PlayerState.Get();
            if (ck::Is_NOT_Valid(PlayerState))
            { return {}; }

            auto FoundPool = _PlayerChannels.Find(PlayerState);
            if (NOT FoundPool || FoundPool->Num() == 0)
            { return {}; }

            auto& RoundRobinIndex = _PlayerRoundRobinIndices.FindOrAdd(PlayerState, 0);
            return DoAcquireChannel_FromPool(*FoundPool, RoundRobinIndex, PlayerState);
        }
        case ECk_ActorRelay_AcquireKind::Any:
        {
            for (auto& [PlayerState, Pool] : _PlayerChannels)
            {
                if (Pool.Num() > 0)
                {
                    auto& RoundRobinIndex = _PlayerRoundRobinIndices.FindOrAdd(PlayerState, 0);
                    if (auto Result = DoSelectChannel_FromPool(Pool, RoundRobinIndex);
                        ck::IsValid(Result))
                    { return Result; }
                }
            }
            for (const auto& [PlayerState, Pool] : _PlayerChannels)
            {
                if (auto Result = DoSelectChannel_OverLimit(Pool);
                    ck::IsValid(Result))
                { return Result; }
            }
            return {};
        }
    }

    return {};
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_ChannelCount_Active() const
    -> int32
{
    if (Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned)
    {
        return _ServerChannels.Num();
    }

    auto TotalCount = 0;
    for (const auto& [PlayerState, Channels] : _PlayerChannels)
    {
        TotalCount += Channels.Num();
    }
    return TotalCount;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_ServerChannels() const
    -> TArray<FCk_ActorRelay_ChannelResult>
{
    CK_ENSURE_IF_NOT(Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned,
        TEXT("Get_ServerChannels() called on a PlayerOwned group [{}]. It has no server channels."),
        Get_GroupTag())
    { return {}; }

    auto Channels = TArray<FCk_ActorRelay_ChannelResult>{};

    for (const auto& ChannelPtr : _ServerChannels)
    {
        const auto Channel = ChannelPtr.Get();

        if (ck::Is_NOT_Valid(Channel))
        { continue; }

        if (NOT UCk_Utils_EntityBridge_UE::Get_HasEntity(Channel))
        { continue; }

        const auto ChannelEntity = UCk_Utils_EntityBridge_UE::TryGet_Entity(Channel);
        Channels.Add(FCk_ActorRelay_ChannelResult{TWeakObjectPtr<ACk_ActorRelay_UE>(Channel), ChannelEntity});
    }

    return Channels;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_ServerChannelCount_ForLoad(
        int32 InEntities,
        int32 InReplicatedObjects) const
    -> int32
{
    auto Needed = 0;

    if (const auto MaxEntities = Get_MaxEntitiesPerChannel();
        MaxEntities > 0)
    { Needed = FMath::Max(Needed, FMath::DivideAndRoundUp(InEntities, MaxEntities)); }

    if (const auto MaxReplicatedObjects = Get_MaxReplicatedObjectsPerChannel();
        MaxReplicatedObjects > 0)
    { Needed = FMath::Max(Needed, FMath::DivideAndRoundUp(InReplicatedObjects, MaxReplicatedObjects)); }

    return FMath::Max(_ServerChannels.Num(), FMath::Min(Needed, Get_ChannelCount()));
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Request_EnsureServerChannels(
        int32 InChannelCount)
    -> void
{
    CK_ENSURE_IF_NOT(Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned,
        TEXT("Request_EnsureServerChannels() called on a PlayerOwned group [{}]. It has no server channels."),
        Get_GroupTag())
    { return; }

    if (GetWorld()->IsNetMode(NM_Client))
    { return; }

    const auto NumMissing = FMath::Min(InChannelCount, Get_ChannelCount()) - _ServerChannels.Num();

    if (NumMissing <= 0)
    { return; }

    ck::actorrelay::Log(TEXT("Growing pool for group [{}] by [{}] to [{}] channels (known load)"),
        Get_GroupTag(), NumMissing, _ServerChannels.Num() + NumMissing);

    for (auto Index = 0; Index < NumMissing; ++Index)
    {
        [[maybe_unused]] auto Channel = DoSpawnAndRegister_Channel();
    }
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoAcquireChannel_FromPool(
        TArray<TObjectPtr<ACk_ActorRelay_UE>>& InPool,
        int32& InOutRoundRobinIndex,
        APlayerState* InOwnerPlayerState)
    -> FCk_ActorRelay_ChannelResult
{
    if (auto Result = DoSelectChannel_FromPool(InPool, InOutRoundRobinIndex);
        ck::IsValid(Result))
    { return Result; }

    DoMaybeGrowPool(InPool, InOwnerPlayerState);

    return DoSelectChannel_OverLimit(InPool);
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoSelectChannel_FromPool(
        TArray<TObjectPtr<ACk_ActorRelay_UE>>& InPool,
        int32& InOutRoundRobinIndex) const
    -> FCk_ActorRelay_ChannelResult
{
    const auto Algorithm = Get_SelectionAlgorithm();

    if (Algorithm == ECk_ActorRelay_SelectionAlgorithm::LeastLoaded)
    {
        auto BestChannel = static_cast<ACk_ActorRelay_UE*>(nullptr);
        auto BestCount = TNumericLimits<int32>::Max();

        for (const auto& Channel : InPool)
        {
            if (ck::Is_NOT_Valid(Channel))
            { continue; }

            if (NOT UCk_Utils_EntityBridge_UE::Get_HasEntity(Channel))
            { continue; }

            if (DoGet_IsChannelFull(Channel))
            { continue; }

            const auto EntityCount = DoGet_EntityCountOnChannel(Channel);

            if (EntityCount < BestCount)
            {
                BestCount = EntityCount;
                BestChannel = Channel;
            }
        }

        if (ck::Is_NOT_Valid(BestChannel))
        { return {}; }

        const auto ChannelEntity = UCk_Utils_EntityBridge_UE::TryGet_Entity(BestChannel);
        return FCk_ActorRelay_ChannelResult{TWeakObjectPtr<ACk_ActorRelay_UE>(BestChannel), ChannelEntity};
    }

    auto TriedCount = 0;

    while (TriedCount < InPool.Num())
    {
        InOutRoundRobinIndex = UCk_Utils_Arithmetic_UE::Get_Increment_WithWrap(
            InOutRoundRobinIndex, FCk_IntRange{0, InPool.Num()});

        if (auto Channel = InPool[InOutRoundRobinIndex];
            ck::IsValid(Channel) && UCk_Utils_EntityBridge_UE::Get_HasEntity(Channel) && NOT DoGet_IsChannelFull(Channel))
        {
            const auto ChannelEntity = UCk_Utils_EntityBridge_UE::TryGet_Entity(Channel);
            return FCk_ActorRelay_ChannelResult{TWeakObjectPtr<ACk_ActorRelay_UE>(Channel), ChannelEntity};
        }

        TriedCount++;
    }

    return {};
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoSelectChannel_OverLimit(
        const TArray<TObjectPtr<ACk_ActorRelay_UE>>& InPool)
    -> FCk_ActorRelay_ChannelResult
{
    const auto MaxEntities = Get_MaxEntitiesPerChannel();
    const auto MaxReplicatedObjects = Get_MaxReplicatedObjectsPerChannel();

    if (MaxReplicatedObjects <= 0 && NOT Get_AllowsOverflowWhenPoolIsFull())
    { return {}; }

    const auto PoolIsAtCap = InPool.Num() >= Get_ChannelCount();

    auto EveryChannelIsReady = true;
    auto LeastObjects = static_cast<ACk_ActorRelay_UE*>(nullptr);
    auto LeastEntities = static_cast<ACk_ActorRelay_UE*>(nullptr);

    for (const auto& Channel : InPool)
    {
        if (ck::Is_NOT_Valid(Channel))
        { continue; }

        if (NOT UCk_Utils_EntityBridge_UE::Get_HasEntity(Channel))
        {
            EveryChannelIsReady = false;
            continue;
        }

        const auto EntityCount = DoGet_EntityCountOnChannel(Channel);

        if (LeastEntities == nullptr || EntityCount < DoGet_EntityCountOnChannel(LeastEntities))
        { LeastEntities = Channel; }

        if (MaxEntities > 0 && EntityCount >= MaxEntities)
        { continue; }

        if (LeastObjects == nullptr || Channel->Get_ReplicatedObjectCount() < LeastObjects->Get_ReplicatedObjectCount())
        { LeastObjects = Channel; }
    }

    if (MaxReplicatedObjects > 0 && LeastObjects != nullptr)
    {
        if (PoolIsAtCap && EveryChannelIsReady && NOT _HasReportedOverBudgetAtCap)
        {
            _HasReportedOverBudgetAtCap = true;
            ck::actorrelay::Display(TEXT("Group [{}] is at its cap of [{}] channels and each is at or over its target of [{}] replicated "
                "objects (the lightest has [{}]). Acquires keep going to the lightest channel"),
                Get_GroupTag(), Get_ChannelCount(), MaxReplicatedObjects, LeastObjects->Get_ReplicatedObjectCount());
        }

        return FCk_ActorRelay_ChannelResult{TWeakObjectPtr<ACk_ActorRelay_UE>(LeastObjects),
            UCk_Utils_EntityBridge_UE::TryGet_Entity(LeastObjects)};
    }

    if (NOT Get_AllowsOverflowWhenPoolIsFull() || NOT PoolIsAtCap || NOT EveryChannelIsReady || LeastEntities == nullptr)
    { return {}; }

    if (NOT _HasReportedOverflow)
    {
        _HasReportedOverflow = true;
        ck::actorrelay::Warning(TEXT("Group [{}] is full: [{}] of [{}] channels, each with [{}] entities or more (the emptiest has [{}]). "
            "Acquires now go over that capacity, to the channel with the fewest entities"),
            Get_GroupTag(), InPool.Num(), Get_ChannelCount(), MaxEntities, DoGet_EntityCountOnChannel(LeastEntities));
    }

    return FCk_ActorRelay_ChannelResult{TWeakObjectPtr<ACk_ActorRelay_UE>(LeastEntities),
        UCk_Utils_EntityBridge_UE::TryGet_Entity(LeastEntities)};
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoGet_IsChannelFull(
        ACk_ActorRelay_UE* InChannelActor) const
    -> bool
{
    if (const auto MaxEntities = Get_MaxEntitiesPerChannel();
        MaxEntities > 0 && DoGet_EntityCountOnChannel(InChannelActor) >= MaxEntities)
    { return true; }

    const auto MaxReplicatedObjects = Get_MaxReplicatedObjectsPerChannel();
    return MaxReplicatedObjects > 0 && InChannelActor->Get_ReplicatedObjectCount() >= MaxReplicatedObjects;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoGet_EntityCountOnChannel(
        ACk_ActorRelay_UE* InChannelActor) const
    -> int32
{
    if (ck::Is_NOT_Valid(InChannelActor))
    { return 0; }

    auto ChannelEntity = UCk_Utils_EntityBridge_UE::Get_Entity(InChannelActor);

    if (ck::Is_NOT_Valid(ChannelEntity))
    { return 0; }

    return UCk_Utils_EntityLifetime_UE::Get_LifetimeDependents(ChannelEntity).Num();
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoMaybeGrowPool(
        TArray<TObjectPtr<ACk_ActorRelay_UE>>& InPool,
        APlayerState* InOwnerPlayerState)
    -> void
{
    if (GetWorld()->IsNetMode(NM_Client))
    { return; }

    // Without an entity capacity or a replicated-object budget no channel is ever full: the warm pool is the steady state
    if (Get_MaxEntitiesPerChannel() <= 0 && Get_MaxReplicatedObjectsPerChannel() <= 0)
    { return; }

    if (InPool.Num() >= Get_ChannelCount())
    { return; }

    // Only grow once EVERY channel is ECS-ready AND full: a not-yet-ready channel means a previous
    // grow is still coming online, and bursting past it re-creates the Iris first-packet pressure
    for (const auto& Channel : InPool)
    {
        const auto IsReadyAndFull =
            ck::IsValid(Channel) &&
            UCk_Utils_EntityBridge_UE::Get_HasEntity(Channel) &&
            DoGet_IsChannelFull(Channel);

        if (NOT IsReadyAndFull)
        { return; }
    }

    ck::actorrelay::Log(TEXT("Growing pool for group [{}] to [{}] channels (every channel is at a limit)"),
        Get_GroupTag(), InPool.Num() + 1);

    if (ck::IsValid(InOwnerPlayerState))
    {
        [[maybe_unused]] auto Channel = DoSpawnAndRegister_Channel(
            [InOwnerPlayerState](ACk_ActorRelay_UE* InNewChannel)
            {
                InNewChannel->SetOwner(InOwnerPlayerState);
            });
    }
    else
    {
        [[maybe_unused]] auto Channel = DoSpawnAndRegister_Channel();
    }
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoRegisterChannelActor(
        ACk_ActorRelay_UE* InChannelActor)
    -> bool
{
    if (Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned)
    {
        _ServerChannels.AddUnique(InChannelActor);
        return true;
    }

    // On clients the channel's Owner (a PlayerState) replicates independently of the channel
    // actor and may not have resolved yet — report failure so the caller's retry keeps driving
    // registration instead of silently dropping the channel from the pool forever.
    if (auto OwnerPlayerState = Cast<APlayerState>(InChannelActor->GetOwner());
        ck::IsValid(OwnerPlayerState))
    {
        _PlayerChannels.FindOrAdd(OwnerPlayerState).AddUnique(InChannelActor);
        return true;
    }

    return false;
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoSpawnAndRegister_Channel(
        const TFunction<void(ACk_ActorRelay_UE*)>& InPreFinishSpawnFunc)
    -> ACk_ActorRelay_UE*
{
    const auto ActorClass = Get_ActorClass();

    CK_ENSURE_IF_NOT(ck::IsValid(ActorClass),
        TEXT("ActorClass is invalid for group [{}]"), Get_GroupTag())
    { return nullptr; }

    auto Channel = Cast<ACk_ActorRelay_UE>
    (
        UCk_Utils_Actor_UE::Request_SpawnActor
        (
            FCk_Utils_Actor_SpawnActor_Params{GetWorld(), ActorClass}
            .Set_SpawnPolicy(ECk_Utils_Actor_SpawnActorPolicy::CannotSpawnInPersistentLevel)
            .Set_NetworkingType(ECk_Actor_NetworkingType::Replicated),
            [&](AActor* InActor)
            {
                const auto NewChannel = Cast<ACk_ActorRelay_UE>(InActor);
                NewChannel->InjectGroupSubsystemClass(this->GetClass());

                if (InPreFinishSpawnFunc)
                {
                    InPreFinishSpawnFunc(NewChannel);
                }
            }
        )
    );

    if (ck::IsValid(Channel))
    {
        DoRegisterChannelActor(Channel);
    }

    return Channel;
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    Get_WarmChannelCount() const
    -> int32
{
    const auto WarmCount = Get_PreferredWarmChannelCount();
    return FMath::Clamp(WarmCount, 1, Get_ChannelCount());
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoSpawnChannels_Server()
    -> void
{
    const auto NumChannels = Get_WarmChannelCount();

    ck::actorrelay::Log(TEXT("Spawning [{}] warm server channels (cap [{}]) for group [{}]"),
        NumChannels, Get_ChannelCount(), Get_GroupTag());

    for (auto Index = 0; Index < NumChannels; ++Index)
    {
        [[maybe_unused]] auto Channel = DoSpawnAndRegister_Channel();
    }
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoEnsurePool_ForPlayer(
        APlayerController* InPlayerController)
    -> void
{
    if (ck::Is_NOT_Valid(InPlayerController) || InPlayerController->GetWorld() != GetWorld())
    { return; }

    const auto PlayerState = InPlayerController->PlayerState.Get();

    if (ck::Is_NOT_Valid(PlayerState))
    { return; }

    if (NOT InPlayerController->HasClientLoadedCurrentWorld())
    { return; }

    if (_PlayerChannels.Contains(PlayerState))
    { return; }

    const auto NumChannels = Get_WarmChannelCount();

    ck::actorrelay::Log(TEXT("Spawning [{}] warm player channels (cap [{}]) for PlayerState [{}] of PlayerController [{}] in group [{}]"),
        NumChannels, Get_ChannelCount(), PlayerState->GetName(), InPlayerController->GetName(), Get_GroupTag());

    for (auto Index = 0; Index < NumChannels; ++Index)
    {
        [[maybe_unused]] auto Channel = DoSpawnAndRegister_Channel(
            [PlayerState](ACk_ActorRelay_UE* InNewChannel)
            {
                InNewChannel->SetOwner(PlayerState);
            });
    }
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoDestroyChannels_ForPlayer(
        APlayerState* InPlayerState)
    -> void
{
    const auto FoundPool = _PlayerChannels.Find(InPlayerState);

    if (ck::Is_NOT_Valid(FoundPool, ck::IsValid_Policy_NullptrOnly{}))
    { return; }

    ck::actorrelay::Log(TEXT("Destroying [{}] channels for PlayerState [{}] in group [{}]"),
        FoundPool->Num(), InPlayerState->GetName(), Get_GroupTag());

    DoDestroyChannels(*FoundPool);

    _PlayerChannels.Remove(InPlayerState);
    _PlayerRoundRobinIndices.Remove(InPlayerState);
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoDestroyChannels(
        const TArray<TObjectPtr<ACk_ActorRelay_UE>>& InChannels)
    -> void
{
    for (const auto& Channel : InChannels)
    {
        if (ck::Is_NOT_Valid(Channel))
        { continue; }

        auto ChannelEntity = UCk_Utils_EntityBridge_UE::Get_Entity(Channel);

        if (ck::IsValid(ChannelEntity))
        {
            UCk_Utils_EntityLifetime_UE::Request_DestroyEntity(ChannelEntity);
        }

        Channel->Destroy();
    }
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoReconcile_PlayerPools()
    -> void
{
    if (Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned)
    { return; }

    const auto World = GetWorld();

    if (World->IsNetMode(NM_Client) || NOT World->HasBegunPlay())
    { return; }

    DoPrune_DeadPlayerPools();

    for (auto It = World->GetPlayerControllerIterator(); It; ++It)
    {
        DoEnsurePool_ForPlayer(It->Get());
    }
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    DoPrune_DeadPlayerPools()
    -> void
{
    // KeepAlive keeps the channels for what they lifetime-own; only the unresolvable entry goes
    const auto DestroyChannels = Get_DisconnectPolicy() == ECk_ActorRelay_DisconnectPolicy::DestroyChannels;

    for (auto It = _PlayerChannels.CreateIterator(); It; ++It)
    {
        if (const auto PlayerState = It.Key().Get();
            ck::IsValid(PlayerState) && PlayerState->GetWorld() == GetWorld())
        { continue; }

        if (DestroyChannels)
        {
            ck::actorrelay::Log(TEXT("Destroying [{}] channels of a PlayerState that is gone in group [{}]"),
                It.Value().Num(), Get_GroupTag());
            DoDestroyChannels(It.Value());
        }
        else
        {
            ck::actorrelay::Log(TEXT("Keeping [{}] channels of a PlayerState that is gone in group [{}] (KeepAlive); "
                "they leave the pool"), It.Value().Num(), Get_GroupTag());
        }

        It.RemoveCurrent();
    }

    for (auto It = _PlayerRoundRobinIndices.CreateIterator(); It; ++It)
    {
        if (NOT _PlayerChannels.Contains(It.Key()))
        { It.RemoveCurrent(); }
    }
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    OnPostLoadMapWithWorld(
        UWorld* InWorld)
    -> void
{
    if (ck::Is_NOT_Valid(InWorld))
    { return; }

    // PostLoadMapWithWorld is process-global — under multi-PIE it fires for foreign PIE worlds too,
    // and reacting to one wipes this world's pools (CLAUDE.md "Channel pools")
    if (InWorld != GetWorld())
    { return; }

    if (GetWorld()->IsNetMode(NM_Client))
    { return; }

    ck::actorrelay::Log(TEXT("OnPostLoadMapWithWorld: Cleaning up channels for group [{}]"), Get_GroupTag());

    _ServerRoundRobinIndex = 0;
    _PlayerRoundRobinIndices.Reset();
    _HasReportedOverBudgetAtCap = false;
    _HasReportedOverflow = false;

    _ServerChannels = ck::algo::Filter(_ServerChannels, [&](const ACk_ActorRelay_UE* InChannel)
    {
        return ck::IsValid(InChannel) && InChannel->GetWorld() == InWorld;
    });

    if (Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned)
    {
        if (_ServerChannels.Num() == 0)
        {
            DoSpawnChannels_Server();
        }
    }
    else
    {
        DoReconcile_PlayerPools();
    }
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    OnPostLoginEvent(
        AGameModeBase* InGameMode,
        APlayerController* InNewPlayer)
    -> void
{
    if (Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned)
    { return; }

    DoEnsurePool_ForPlayer(InNewPlayer);
}

auto
    UCk_ActorRelay_Group_Subsystem_Base_UE::
    OnPlayerLogout(
        AGameModeBase* InGameMode,
        AController* InController)
    -> void
{
    if (Get_OwnershipPolicy() == ECk_ActorRelay_OwnershipPolicy::ServerOwned)
    { return; }

    auto PlayerController = Cast<APlayerController>(InController);

    if (ck::Is_NOT_Valid(PlayerController))
    { return; }

    auto PlayerState = PlayerController->PlayerState;

    if (ck::Is_NOT_Valid(PlayerState))
    { return; }

    if (Get_DisconnectPolicy() == ECk_ActorRelay_DisconnectPolicy::DestroyChannels)
    {
        ck::actorrelay::Log(TEXT("OnPlayerLogout: Destroying channels for player [{}] in group [{}]"),
            PlayerController->GetName(), Get_GroupTag());

        DoDestroyChannels_ForPlayer(PlayerState);
    }
}

// --------------------------------------------------------------------------------------------------------------------
