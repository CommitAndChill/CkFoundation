#include "CkActorRelay_Utils.h"

#include "CkActorRelay_GroupSubsystem.h"
#include "CkActorRelay_Subsystem.h"

#include "CkActorRelay/CkActorRelay_Log.h"

#include "CkCore/Debug/CkDebug_Utils.h"

#include "CkEcs/EntityLifetime/CkEntityLifetime_Utils.h"
#include "CkEcs/EntityBridge/CkEntityBridge_Utils.h"

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_Utils_PendingActorRelay_UE::
    Promise_OnAcquired(
        FCk_Handle_PendingActorRelay& InPending,
        const FCk_Delegate_ActorRelay_Acquired& InDelegate)
    -> void
{
    CK_ENSURE_IF_NOT(InDelegate.IsBound(),
        TEXT("Promise_OnAcquired called with an unbound dynamic delegate"))
    { return; }

    auto GroupSubsystem = InPending._GroupSubsystem.Get();
    CK_ENSURE_IF_NOT(ck::IsValid(GroupSubsystem),
        TEXT("Promise_OnAcquired called on an invalid pending handle (no group subsystem)"))
    { return; }

    GroupSubsystem->DoPromise_OnAcquired(InPending,
        [InDelegate](FCk_ActorRelay_ChannelResult InResult) { InDelegate.ExecuteIfBound(InResult); },
        [InDelegate]() { return InDelegate.IsBound(); });
}

auto
    UCk_Utils_PendingActorRelay_UE::
    Promise_OnAcquired(
        FCk_Handle_PendingActorRelay& InPending,
        TFunction<void(FCk_ActorRelay_ChannelResult)> InCallback)
    -> void
{
    CK_ENSURE_IF_NOT(static_cast<bool>(InCallback),
        TEXT("Promise_OnAcquired called with an empty callback"))
    { return; }

    auto GroupSubsystem = InPending._GroupSubsystem.Get();
    CK_ENSURE_IF_NOT(ck::IsValid(GroupSubsystem),
        TEXT("Promise_OnAcquired called on an invalid pending handle (no group subsystem)"))
    { return; }

    GroupSubsystem->DoPromise_OnAcquired(InPending, MoveTemp(InCallback), {});
}

auto
    UCk_Utils_PendingActorRelay_UE::
    Get_IsValid(
        const FCk_Handle_PendingActorRelay& InHandle)
    -> bool
{
    return ck::IsValid(InHandle);
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_Utils_ActorRelay_UE::
    Request_AcquireChannel(
        const UObject* InWorldContextObject,
        FGameplayTag InGroupTag)
    -> FCk_Handle_PendingActorRelay
{
    CK_ENSURE_IF_NOT(ck::IsValid(InWorldContextObject),
        TEXT("WorldContextObject is invalid when acquiring channel"))
    { return {}; }

    auto World = InWorldContextObject->GetWorld();

    CK_ENSURE_IF_NOT(ck::IsValid(World),
        TEXT("World is invalid when acquiring channel"))
    { return {}; }

    auto RelaySubsystem = World->GetSubsystem<UCk_ActorRelay_Subsystem_UE>();

    CK_ENSURE_IF_NOT(ck::IsValid(RelaySubsystem),
        TEXT("ActorRelay subsystem is invalid when acquiring channel"))
    { return {}; }

    return RelaySubsystem->Request_AcquireChannel(InGroupTag);
}

auto
    UCk_Utils_ActorRelay_UE::
    TryAcquire_Channel(
        const UObject* InWorldContextObject,
        FGameplayTag InGroupTag)
    -> FCk_ActorRelay_ChannelResult
{
    CK_ENSURE_IF_NOT(ck::IsValid(InWorldContextObject),
        TEXT("WorldContextObject is invalid when trying to acquire channel"))
    { return {}; }

    auto World = InWorldContextObject->GetWorld();

    CK_ENSURE_IF_NOT(ck::IsValid(World),
        TEXT("World is invalid when trying to acquire channel"))
    { return {}; }

    auto RelaySubsystem = World->GetSubsystem<UCk_ActorRelay_Subsystem_UE>();

    CK_ENSURE_IF_NOT(ck::IsValid(RelaySubsystem),
        TEXT("ActorRelay subsystem is invalid when trying to acquire channel"))
    { return {}; }

    auto GroupSubsystem = RelaySubsystem->Get_GroupSubsystem(InGroupTag);

    CK_ENSURE_IF_NOT(ck::IsValid(GroupSubsystem),
        TEXT("Cannot try to acquire channel: group subsystem for tag [{}] is invalid"), InGroupTag)
    { return {}; }

    auto Pending = GroupSubsystem->Request_AcquireChannel();

    if (ck::Is_NOT_Valid(Pending))
    { return {}; }

    return GroupSubsystem->Try_ResolvePending(Pending);
}

auto
    UCk_Utils_ActorRelay_UE::
    Get_ServerChannels(
        const UObject* InWorldContextObject,
        FGameplayTag InGroupTag)
    -> TArray<FCk_ActorRelay_ChannelResult>
{
    CK_ENSURE_IF_NOT(ck::IsValid(InWorldContextObject),
        TEXT("WorldContextObject is invalid when getting server channels"))
    { return {}; }

    auto World = InWorldContextObject->GetWorld();

    CK_ENSURE_IF_NOT(ck::IsValid(World),
        TEXT("World is invalid when getting server channels"))
    { return {}; }

    auto RelaySubsystem = World->GetSubsystem<UCk_ActorRelay_Subsystem_UE>();

    CK_ENSURE_IF_NOT(ck::IsValid(RelaySubsystem),
        TEXT("ActorRelay subsystem is invalid when getting server channels"))
    { return {}; }

    auto GroupSubsystem = RelaySubsystem->Get_GroupSubsystem(InGroupTag);

    CK_ENSURE_IF_NOT(ck::IsValid(GroupSubsystem),
        TEXT("Cannot get server channels: group subsystem for tag [{}] is invalid"), InGroupTag)
    { return {}; }

    return GroupSubsystem->Get_ServerChannels();
}

auto
    UCk_Utils_ActorRelay_UE::
    Request_AcquireChannel_ForPlayer(
        const UObject* InWorldContextObject,
        FGameplayTag InGroupTag,
        APlayerState* InPlayerState)
    -> FCk_Handle_PendingActorRelay
{
    CK_ENSURE_IF_NOT(ck::IsValid(InWorldContextObject),
        TEXT("WorldContextObject is invalid when acquiring channel for player"))
    { return {}; }

    auto World = InWorldContextObject->GetWorld();

    CK_ENSURE_IF_NOT(ck::IsValid(World),
        TEXT("World is invalid when acquiring channel for player"))
    { return {}; }

    auto RelaySubsystem = World->GetSubsystem<UCk_ActorRelay_Subsystem_UE>();

    CK_ENSURE_IF_NOT(ck::IsValid(RelaySubsystem),
        TEXT("ActorRelay subsystem is invalid when acquiring channel for player"))
    { return {}; }

    return RelaySubsystem->Request_AcquireChannel_ForPlayer(InGroupTag, InPlayerState);
}

auto
    UCk_Utils_ActorRelay_UE::
    Get_ChannelEntityCount(
        const FCk_ActorRelay_ChannelResult& InChannelResult)
    -> int32
{
    if (ck::Is_NOT_Valid(InChannelResult))
    { return 0; }

    return UCk_Utils_EntityLifetime_UE::Get_LifetimeDependents(InChannelResult.Get_ChannelEntity()).Num();
}

auto
    UCk_Utils_ActorRelay_UE::
    Get_IsChannelResultValid(
        const FCk_ActorRelay_ChannelResult& InChannelResult)
    -> bool
{
    return ck::IsValid(InChannelResult);
}

// --------------------------------------------------------------------------------------------------------------------
