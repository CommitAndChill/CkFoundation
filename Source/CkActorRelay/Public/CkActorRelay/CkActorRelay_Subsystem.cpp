#include "CkActorRelay_Subsystem.h"

#include "CkActorRelay_GroupSubsystem.h"

#include "CkActorRelay/CkActorRelay_Log.h"

#include "CkCore/Debug/CkDebug_Utils.h"

#include <UnrealEngine.h>
#include <GameFramework/PlayerController.h>

// --------------------------------------------------------------------------------------------------------------------

namespace ck_actorrelay_subsystem
{
    constexpr auto ReconcileIntervalSeconds = 0.1f;
    constexpr auto ControllerWithoutPlayerStateReportSeconds = 10.0;
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_ActorRelay_Subsystem_UE::
    Initialize(
        FSubsystemCollectionBase& InCollection)
    -> void
{
    Super::Initialize(InCollection);

    if (GetWorld()->IsNetMode(NM_Client))
    { return; }

    // Wall clock and level-triggered on purpose: see Claude.md "Channel pools"
    auto WeakThis = TWeakObjectPtr(this);
    _ReconcileTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateLambda([WeakThis](float /*InDeltaSeconds*/) -> bool
        {
            if (ck::Is_NOT_Valid(WeakThis))
            { return false; }

            WeakThis->DoReconcile_PlayerPools();
            return true;
        }), ck_actorrelay_subsystem::ReconcileIntervalSeconds);
}

auto
    UCk_ActorRelay_Subsystem_UE::
    Deinitialize()
    -> void
{
    if (_ReconcileTickerHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(_ReconcileTickerHandle);
        _ReconcileTickerHandle.Reset();
    }

    Super::Deinitialize();
}

auto
    UCk_ActorRelay_Subsystem_UE::
    DoReconcile_PlayerPools()
    -> void
{
    const auto World = GetWorld();

    if (ck::Is_NOT_Valid(World) || World->bIsTearingDown || World->IsNetMode(NM_Client) || NOT World->HasBegunPlay())
    { return; }

    const auto PIEIDOverride = FTemporaryPlayInEditorIDOverride{World->GetOutermost()->GetPIEInstanceID()};

    for (const auto& [GroupTag, WeakGroup] : _RegisteredGroups)
    {
        if (const auto Group = WeakGroup.Get();
            ck::IsValid(Group))
        {
            Group->DoReconcile_PlayerPools();
        }
    }

    DoReport_ControllersWithoutPlayerState();
}

auto
    UCk_ActorRelay_Subsystem_UE::
    DoReport_ControllersWithoutPlayerState()
    -> void
{
    const auto World = GetWorld();
    const auto Now = FPlatformTime::Seconds();

    for (auto It = World->GetPlayerControllerIterator(); It; ++It)
    {
        const auto PlayerController = It->Get();

        if (ck::Is_NOT_Valid(PlayerController) ||
            ck::IsValid(PlayerController->PlayerState) ||
            NOT PlayerController->HasClientLoadedCurrentWorld())
        { continue; }

        auto& Entry = _ControllersWithoutPlayerState.FindOrAdd(PlayerController, FControllerWithoutPlayerState{Now});

        if (Entry._Reported || Now - Entry._FirstSeenSeconds < ck_actorrelay_subsystem::ControllerWithoutPlayerStateReportSeconds)
        { continue; }

        Entry._Reported = true;
        ck::actorrelay::Warning(TEXT("PlayerController [{}] has loaded this world but has had no PlayerState for [{:.1f}]s: "
            "none of its player-owned relay channels can be built, so nothing it sends through them reaches the server"),
            PlayerController, Now - Entry._FirstSeenSeconds);
    }

    for (auto It = _ControllersWithoutPlayerState.CreateIterator(); It; ++It)
    {
        if (const auto PlayerController = It.Key().Get();
            ck::Is_NOT_Valid(PlayerController) || ck::IsValid(PlayerController->PlayerState))
        { It.RemoveCurrent(); }
    }
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_ActorRelay_Subsystem_UE::
    Get_GroupSubsystem(
        const FGameplayTag& InGroupTag) const
    -> UCk_ActorRelay_Group_Subsystem_Base_UE*
{
    auto FoundSubsystem = _RegisteredGroups.Find(InGroupTag);

    CK_ENSURE_IF_NOT(FoundSubsystem != nullptr,
        TEXT("No ActorRelay group registered for tag [{}]"), InGroupTag)
    { return {}; }

    CK_ENSURE_IF_NOT(ck::IsValid(FoundSubsystem->Get()),
        TEXT("ActorRelay group subsystem for tag [{}] is no longer valid"), InGroupTag)
    { return {}; }

    return FoundSubsystem->Get();
}

auto
    UCk_ActorRelay_Subsystem_UE::
    Request_AcquireChannel(
        const FGameplayTag& InGroupTag)
    -> FCk_Handle_PendingActorRelay
{
    auto GroupSubsystem = Get_GroupSubsystem(InGroupTag);

    CK_ENSURE_IF_NOT(ck::IsValid(GroupSubsystem),
        TEXT("Cannot acquire channel: group subsystem for tag [{}] is invalid"), InGroupTag)
    { return {}; }

    return GroupSubsystem->Request_AcquireChannel();
}

auto
    UCk_ActorRelay_Subsystem_UE::
    Request_AcquireChannel_ForPlayer(
        const FGameplayTag& InGroupTag,
        APlayerState* InPlayerState)
    -> FCk_Handle_PendingActorRelay
{
    auto GroupSubsystem = Get_GroupSubsystem(InGroupTag);

    CK_ENSURE_IF_NOT(ck::IsValid(GroupSubsystem),
        TEXT("Cannot acquire channel for player: group subsystem for tag [{}] is invalid"), InGroupTag)
    { return {}; }

    return GroupSubsystem->Request_AcquireChannel_ForPlayer(InPlayerState);
}

auto
    UCk_ActorRelay_Subsystem_UE::
    DoRegisterGroup(
        UCk_ActorRelay_Group_Subsystem_Base_UE* InGroupSubsystem)
    -> void
{
    CK_ENSURE_IF_NOT(ck::IsValid(InGroupSubsystem),
        TEXT("Attempting to register an invalid group subsystem"))
    { return; }

    const auto GroupTag = InGroupSubsystem->Get_GroupTag();

    CK_ENSURE_IF_NOT(GroupTag.IsValid(),
        TEXT("Attempting to register a group subsystem with an invalid GroupTag"))
    { return; }

    CK_ENSURE_IF_NOT(NOT _RegisteredGroups.Contains(GroupTag),
        TEXT("Duplicate ActorRelay group registration for tag [{}]"), GroupTag)
    { return; }

    _RegisteredGroups.Add(GroupTag, InGroupSubsystem);

    ck::actorrelay::Log(TEXT("Registered ActorRelay group [{}] with subsystem [{}]"),
        GroupTag, InGroupSubsystem->GetClass()->GetName());
}

auto
    UCk_ActorRelay_Subsystem_UE::
    DoUnregisterGroup(
        UCk_ActorRelay_Group_Subsystem_Base_UE* InGroupSubsystem)
    -> void
{
    if (ck::Is_NOT_Valid(InGroupSubsystem))
    { return; }

    const auto GroupTag = InGroupSubsystem->Get_GroupTag();

    if (NOT GroupTag.IsValid())
    { return; }

    _RegisteredGroups.Remove(GroupTag);

    ck::actorrelay::Verbose(TEXT("Unregistered ActorRelay group [{}]"), GroupTag);
}

// --------------------------------------------------------------------------------------------------------------------
