#include "CkActorRelay_Actor.h"

#include "CkActorRelay_GroupSubsystem.h"

#include "CkActorRelay/CkActorRelay_Log.h"
#include "CkActorRelay/Settings/CkActorRelay_Settings.h"

#include "CkCore/Ensure/CkEnsure.h"

#include "CkEcs/Handle/CkHandle.h"
#include "CkEcs/EntityBridge/CkEntityBridge_Utils.h"
#include "CkEcs/Snapshot/CkSaveKey_Fragment.h"
#include "CkEcsExt/EntityScript/CkEntityScript_WithActor.h"

#include <Net/UnrealNetwork.h>
#include <Net/Core/PushModel/PushModel.h>

// --------------------------------------------------------------------------------------------------------------------

ACk_ActorRelay_UE::
    ACk_ActorRelay_UE()
{
    bReplicates = true;
    bAlwaysRelevant = true;
    bReplicateUsingRegisteredSubObjectList = true;
    PrimaryActorTick.bCanEverTick = false;
    PrimaryActorTick.bTickEvenWhenPaused = false;

    _EntityBridge = CreateDefaultSubobject<UCk_EntityBridge_ActorComponent_UE>(TEXT("EntityBridge"));
}

auto
    ACk_ActorRelay_UE::
    BeginPlay()
    -> void
{
    Super::BeginPlay();

    _EntityBridge->Request_SpawnLinkedEntity(UCk_EntityScript_WithActor_UE::StaticClass());

    OnRep_GroupSubsystemClass();
}

auto
    ACk_ActorRelay_UE::
    GetLifetimeReplicatedProps(
        TArray<FLifetimeProperty>& OutLifetimeProps) const
    -> void
{
    Super::GetLifetimeReplicatedProps(OutLifetimeProps);

    constexpr auto Params = FDoRepLifetimeParams{COND_None, REPNOTIFY_Always, true};

    DOREPLIFETIME_WITH_PARAMS_FAST(ThisType, _GroupSubsystemClass, Params);
}

auto
    ACk_ActorRelay_UE::
    OnReplicatedObjectRegistered()
    -> void
{
    ++_ReplicatedObjectCount;

    const auto Threshold = UCk_Utils_ActorRelay_Settings_UE::Get_ReplicatedObjectWarningThreshold();

    if (Threshold <= 0 || NOT _ReplicatedObjectWarningIsArmed || _ReplicatedObjectCount < Threshold)
    { return; }

    _ReplicatedObjectWarningIsArmed = false;

    ck::actorrelay::Warning(TEXT("Relay channel [{}] of group [{}] hosts [{}] replicated objects (warning threshold [{}]). They "
        "replicate as one Iris root object with a fixed send limit: a client that joins past that limit is dropped. Spread what the "
        "channel hosts over more channels"),
        this, _GroupSubsystemClass, _ReplicatedObjectCount, Threshold);
}

auto
    ACk_ActorRelay_UE::
    OnReplicatedObjectUnregistered()
    -> void
{
    --_ReplicatedObjectCount;

    constexpr auto RearmFraction = 0.8f;

    if (_ReplicatedObjectCount < UCk_Utils_ActorRelay_Settings_UE::Get_ReplicatedObjectWarningThreshold() * RearmFraction)
    { _ReplicatedObjectWarningIsArmed = true; }
}

auto
    ACk_ActorRelay_UE::
    InjectGroupSubsystemClass(
        TSubclassOf<UCk_ActorRelay_Group_Subsystem_Base_UE> InGroupSubsystemClass)
    -> void
{
    _GroupSubsystemClass = InGroupSubsystemClass;
    MARK_PROPERTY_DIRTY_FROM_NAME(ThisType, _GroupSubsystemClass, this);
}

auto
    ACk_ActorRelay_UE::
    OnRep_GroupSubsystemClass()
    -> void
{
    if (ck::Is_NOT_Valid(_GroupSubsystemClass))
    { return; }

    if (ck::IsValid(_GroupSubsystem))
    { return; }

    if (DoTryRegisterWithGroupSubsystem())
    { return; }

    ck::actorrelay::Verbose(TEXT("GroupSubsystem not yet resolved for ActorRelay. Will retry every 100ms"));

    // Wall clock on purpose: a snapshot load freezes game time (M-C), and FTimerManager ticks the DILATED delta
    // (LevelTick.cpp:1787) — a channel that only becomes ready on a game-time poll would never become ready
    // during a load.
    auto WeakThis = TWeakObjectPtr(this);
    _RegistrationRetryTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateLambda([WeakThis](float /*InDeltaSeconds*/) -> bool
        {
            if (ck::Is_NOT_Valid(WeakThis))
            { return false; }

            if (NOT WeakThis->DoTryRegisterWithGroupSubsystem())
            { return true; }

            ck::actorrelay::Verbose(TEXT("Successfully registered ActorRelay with GroupSubsystem"));
            WeakThis->_RegistrationRetryTickerHandle.Reset();
            return false;
        }), 0.1f);
}

auto
    ACk_ActorRelay_UE::
    EndPlay(
        const EEndPlayReason::Type InEndPlayReason)
    -> void
{
    DoStop_PollTickers();

    Super::EndPlay(InEndPlayReason);
}

auto
    ACk_ActorRelay_UE::
    DoStop_PollTickers()
    -> void
{
    // An FTSTicker delegate is owned by the core ticker, not by the world, so a dying relay has to take its own
    // polls with it or they keep firing (harmlessly, against a stale weak pointer) for the rest of the process.
    if (_RegistrationRetryTickerHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(_RegistrationRetryTickerHandle);
        _RegistrationRetryTickerHandle.Reset();
    }

    if (_BroadcastReadyTickerHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(_BroadcastReadyTickerHandle);
        _BroadcastReadyTickerHandle.Reset();
    }
}

auto
    ACk_ActorRelay_UE::
    DoTryRegisterWithGroupSubsystem()
    -> bool
{
    auto GroupSubsystem = Cast<UCk_ActorRelay_Group_Subsystem_Base_UE>(GetWorld()->GetSubsystemBase(_GroupSubsystemClass));

    if (ck::Is_NOT_Valid(GroupSubsystem))
    {
        ck::actorrelay::Verbose(TEXT("Relay [{}]: group subsystem [{}] not found yet"),
            this, _GroupSubsystemClass);
        return false;
    }

    if (NOT GroupSubsystem->DoRegisterChannelActor(this))
    {
        ck::actorrelay::Verbose(TEXT("Relay [{}]: subsystem [{}] found but registration not possible yet (Owner [{}] not a resolvable PlayerState)"),
            this, GroupSubsystem, GetOwner());
        return false;
    }

    _GroupSubsystem = GroupSubsystem;

    ck::actorrelay::Verbose(TEXT("Relay [{}]: registered with [{}] (Owner [{}])"),
        this, GroupSubsystem, GetOwner());

    DoStamp_SaveKey();
    DoStartBroadcastWhenReadyPolling();

    return true;
}

auto
    ACk_ActorRelay_UE::
    DoStamp_SaveKey()
    -> void
{
    const auto GroupSubsystem = _GroupSubsystem.Get();

    const auto GroupSubsystemIsValid = ck::IsValid(GroupSubsystem);
    CK_ENSURE_IF_NOT(GroupSubsystemIsValid,
        TEXT("Relay [{}]: cannot derive a SaveKey — registration reported success with no resolved group subsystem"), this)
    { return; }

    // Derived from the GROUP TAG alone: a channel has no identity beyond its group, and pool ordering/growth is
    // demand-driven, so there is nothing per-instance that is stable across two runs. A pool of N live channels
    // therefore shares one key and N saved channel rows rendezvous onto a single fresh channel, so none of them is left
    // unresolvable. What the saved channels hosted does not follow the rows onto that one channel: for a server-owned
    // group the loader spreads it over the live channels (CkSnapshot CLAUDE.md), since the channels are interchangeable.
    const auto SaveKeyIdentity = GroupSubsystem->Get_GroupTag().GetTagName().ToString();

    UCk_Utils_EntityBridge_UE::Promise_OnEntityLinked(this,
        [SaveKeyIdentity](AActor*, FCk_Handle InChannelEntity) -> void
        {
            ck::save_key::AssignSharedRendezvousGroup(InChannelEntity, SaveKeyIdentity);
        });
}

auto
    ACk_ActorRelay_UE::
    DoStartBroadcastWhenReadyPolling()
    -> void
{
    auto WeakThis = TWeakObjectPtr(this);
    auto TryBroadcast = [WeakThis]() -> bool
    {
        if (ck::Is_NOT_Valid(WeakThis))
        { return true; }

        auto Subsystem = WeakThis->_GroupSubsystem.Get();
        if (ck::Is_NOT_Valid(Subsystem))
        { return false; }

        if (NOT UCk_Utils_EntityBridge_UE::Get_HasEntity(WeakThis.Get()))
        { return false; }

        Subsystem->DoBroadcastChannelReadyChanged();
        return true;
    };

    if (TryBroadcast())
    { return; }

    // Wall clock on purpose: a snapshot load freezes game time (M-C), and FTimerManager ticks the DILATED delta
    // (LevelTick.cpp:1787) — a channel that only becomes ready on a game-time poll would never become ready
    // during a load. This poll IS the loader's client-release conjunct, so freezing it wedges the very thing the
    // hold is waiting for.
    _BroadcastReadyTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateLambda([WeakThis, TryBroadcast](float /*InDeltaSeconds*/) -> bool
        {
            if (ck::Is_NOT_Valid(WeakThis))
            { return false; }

            if (NOT TryBroadcast())
            { return true; }

            WeakThis->_BroadcastReadyTickerHandle.Reset();
            return false;
        }), 0.1f);
}

// --------------------------------------------------------------------------------------------------------------------
