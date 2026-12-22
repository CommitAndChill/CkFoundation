#include "CkEntityReplicationDriver_Fragment.h"

#include "CkEcs/EntityBridge/CkEntityBridge_Utils.h"

#include "CkCore/Algorithms/CkAlgorithms.h"
#include "CkCore/Object/CkObject_Utils.h"
#include "CkCore/Payload/CkPayload.h"

#include "CkEcs/CkEcsLog.h"
#include "CkEcs/ContextOwner/CkContextOwner_Utils.h"
#include "CkEcs/EntityConstructionScript/CkEntity_ConstructionScript.h"
#include "CkEcs/EntityLifetime/CkEntityLifetime_Utils.h"
#include "CkEcs/EntityScript/CkEntityScript_Utils.h"
#include "CkEcs/Handle/CkHandle_Utils.h"
#include "CkEcs/Subsystem/CkEcsWorld_Subsystem.h"
#include "CkEcs/EntityScript/CkEntityScript.h"

#include "CkEcs/Net/CkNet_Utils.h"
#include "CkEcs/Net/EntityReplicationDriver/CkEntityReplicationDriver_Utils.h"

#include "Net/Core/PushModel/PushModel.h"

#include <Engine/World.h>
#include <Engine/LocalPlayer.h>

#include <Engine/NetDriver.h>
#include <Net/UnrealNetwork.h>

#if UE_WITH_IRIS
#include <Net/Iris/ReplicationSystem/ReplicationSystemUtil.h>
#endif

// --------------------------------------------------------------------------------------------------------------------

UCk_Fragment_EntityReplicationDriver_Rep::
    UCk_Fragment_EntityReplicationDriver_Rep(
        const FObjectInitializer& InObjInitializer)
    : Super(InObjInitializer)
{
    _Fragments._OwningDriver = this;

    if (IsTemplate())
    { return; }

    auto World = UObject::GetWorld();

    if (ck::Is_NOT_Valid(World))
    {
        // ROOT FAILURE, loud on purpose: _AssociatedEntity is created ONLY here, so a driver built before
        // its outer Actor had a UWorld can never commit, and every child driver that names it as owner
        // stays parked on it for good. See CkEcs/CLAUDE.md.
        ck::ecs::Warning(TEXT("EntityReplicationDriver constructed with NO valid UWorld (Outer=[{}]). Its associated "
            "entity can never be created, permanently stranding any dependent child drivers on the client."), GetOuter());
        return;
    }

    // Creating via registry since we want 'Request_SetupEntityWithLifetimeOwner' to execute during the OnRep_XYZ
    auto TransientHandle = UCk_Utils_EcsWorld_Subsystem_UE::Get_TransientEntity(World);
    auto RegistryView = TransientHandle.Get_RegistryView();
    _AssociatedEntity = UCk_Utils_EntityLifetime_UE::Request_CreateEntity(RegistryView);

    if (World->IsNetMode(NM_Client))
    { _AssociatedEntity.Add<ck::FTag_EntityReplicationDriver_AwaitingConstruction>(); }
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Get_IsReplicationCompleteOnAllDependents() const
        -> bool
{
    if (const auto Entity = Get_AssociatedEntity();
        UCk_Utils_Net_UE::Get_IsEntityNetMode_Host(Entity))
    { return true; }

    return Get_ExpectedNumberOfDependentReplicationDrivers() == _NumSyncedDependentReplicationDrivers;
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    GetLifetimeReplicatedProps(
        TArray<FLifetimeProperty>& OutLifetimeProps) const
    -> void
{
    Super::GetLifetimeReplicatedProps(OutLifetimeProps);

    constexpr auto Params = FDoRepLifetimeParams{COND_Custom, REPNOTIFY_OnChanged, true};

    DOREPLIFETIME_WITH_PARAMS_FAST(ThisType, _ReplicationData, Params);
    DOREPLIFETIME_WITH_PARAMS_FAST(ThisType, _ReplicationData_EntityScript, Params);
    DOREPLIFETIME_WITH_PARAMS_FAST(ThisType, _ReplicationData_Ability, Params);
    DOREPLIFETIME_WITH_PARAMS_FAST(ThisType, _ExpectedNumberOfDependentReplicationDrivers, Params);

    constexpr auto FragmentParams = FDoRepLifetimeParams{COND_None, REPNOTIFY_Always, true};
    DOREPLIFETIME_WITH_PARAMS_FAST(ThisType, _Fragments, FragmentParams);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    PostLink()
    -> void
{
    auto Entity = Get_AssociatedEntity();
    if (ck::Is_NOT_Valid(Entity))
    { return; }

    // Link is pure bookkeeping: FProcessor_ReplicatedFragments_Dispatch applies these entries later
    // in the frame, after OnConstructed-driven composition has run.
    for (auto& Entry : _Fragments._Items)
    {
        const auto* Handler = FCk_PersistenceHandlerRegistry::Resolve(Entry.Data.GetScriptStruct());
        if (Handler == nullptr || NOT Handler->NetApply)
        { continue; }

        Entry._PendingApply = true;
        Entry._PendingSinceRealTimeSeconds = 0.0;
        Entity.AddOrGet<ck::FTag_RepFragments_PendingApply>();
    }
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    GetReplicatedCustomConditionState(
        FCustomPropertyConditionState& OutActiveState) const
    -> void
{
    Super::GetReplicatedCustomConditionState(OutActiveState);

    DOREPCUSTOMCONDITION_ACTIVE_FAST(ThisType, _ReplicationData, ck::IsValid(Get_AssociatedEntity()));
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    OnRep_ReplicationData()
    -> void
{
    DoOnRep_ReplicationData();
    DoResume_ParkedChildren();
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    OnRep_ReplicationData_EntityScript()
    -> void
{
    DoOnRep_ReplicationData_EntityScript();
    DoResume_ParkedChildren();
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    OnRep_ReplicationData_Ability()
    -> void
{
    DoOnRep_ReplicationData_Ability();
    DoResume_ParkedChildren();
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoOnRep_ReplicationData()
    -> void
{
    if (_ReplicationDataKind != ECk_EntityReplicationDriver_DataKind::None)
    {
        DoReparent_ToOwningEntityDriver();
        return;
    }

    if (ck::Is_NOT_Valid(_AssociatedEntity)) { return; }
    if ([[maybe_unused]] const auto ShouldSkipIfAllObjectsAreNotYetResolved =
        AnyOf(_ReplicationData.Get_ReplicatedObjectsData().Get_Objects(), ck::algo::Is_NOT_Valid{}))
    { return; }

    // --------------------------------------------------------------------------------------------------------------------

    const auto& OwningEntityDriver = _ReplicationData.Get_OwningEntityDriver();

    if (ck::Is_NOT_Valid(OwningEntityDriver))
    {
        DoUnpark();
        DoReport_UnresolvedOwningEntityDriver();
        return;
    }

    const auto IsSelfReferencing = OwningEntityDriver == this;
    const auto OwningEntity = IsSelfReferencing
        ? UCk_Utils_EcsWorld_Subsystem_UE::Get_TransientEntity(GetWorld())
        : OwningEntityDriver->Get_AssociatedEntity();

    if (ck::Is_NOT_Valid(OwningEntity))
    {
        // NOT a wait: a client driver's _AssociatedEntity is only ever set in its ctor, so an owner without one
        // never commits and never resumes this child. Root cause is the ctor no-world warning.
        ck::ecs::Warning(TEXT("Replicated child driver [{}] cannot construct: owner driver [{}] has no valid associated "
            "entity and will never commit. Child parked on an owner that never resumes it."), this, OwningEntityDriver);
        OwningEntityDriver->_PendingChildEntityConstructions.AddUnique(this);
        return;
    }

    if (Get_IsUncommittedOwningEntityDriver(OwningEntityDriver))
    {
        DoPark_OnOwningEntityDriver(OwningEntityDriver, ECk_EntityReplicationDriver_DataKind::Entity);
        return;
    }

    // --------------------------------------------------------------------------------------------------------------------

    const auto& ConstructionInfos = _ReplicationData.Get_ConstructionInfos();

    CK_ENSURE_IF_NOT(NOT ConstructionInfos.IsEmpty(),
        TEXT("ConstructionInfos is empty. Unable to proceed with replicating the Entity.{}"), ck::Context(this))
    { return; }

    for (const auto& ConstructionInfo : ConstructionInfos)
    {
        CK_ENSURE_IF_NOT(ck::IsValid(ConstructionInfo.Get_ConstructionScript()),
            TEXT("ConstructionScript is [{}]. Unable to proceed with replicating the Entity"),
            ConstructionInfo.Get_ConstructionScript())
        { return; }
    }

    // --------------------------------------------------------------------------------------------------------------------

    _AssociatedEntity.AddOrGet<ck::FFragment_IncomingReplicationDriver>()._Driver = this;
    DoCommit_Construction(ECk_EntityReplicationDriver_DataKind::Entity);

    _AssociatedEntity._ReplicationDriver = this;

    UCk_Utils_EntityLifetime_UE::Request_SetupEntityWithLifetimeOwner(_AssociatedEntity, OwningEntity);

    UCk_Utils_Net_UE::Add(_AssociatedEntity, FCk_Net_ConnectionSettings
    {
        ECk_Replication::Replicates,
        ECk_Net_NetModeType::Client,
        ECk_Net_EntityNetRole::Proxy
    });

    for (const auto& ConstructionInfo : ConstructionInfos)
    { ck::entity_replication_driver::Construct_FromInfo(ConstructionInfo, _AssociatedEntity); }

    UCk_Utils_ReplicatedObjects_UE::Add(_AssociatedEntity, FCk_ReplicatedObjects{}.
        Set_ReplicatedObjects(FCk_ReplicatedObjects::ToStrong(_ReplicationData.Get_ReplicatedObjectsData().Get_Objects())));

    // --------------------------------------------------------------------------------------------------------------------

    // Make sure to call this on "self" since the # of dependent rep driver include "self" as well
    DoAdd_SyncedDependentReplicationDriver();

    // A Replicated Entity built from inside the OwningEntity's ConstructionScript is a dependent of it
    if (_ReplicationData.Get_IsOwningEntityDriverDependentOnThis() && NOT IsSelfReferencing)
    {
        DoTryAdd_SyncedDependentOf(OwningEntityDriver);
    }
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoOnRep_ReplicationData_EntityScript() -> void
{
    if (_ReplicationDataKind != ECk_EntityReplicationDriver_DataKind::None)
    {
        DoReparent_ToOwningEntityDriver();
        return;
    }

    if (ck::Is_NOT_Valid(_AssociatedEntity)) { return; }
    if ([[maybe_unused]] const auto ShouldSkipIfAllObjectsAreNotYetResolved =
        AnyOf(_ReplicationData_EntityScript.Get_ReplicatedObjectsData().Get_Objects(), ck::algo::Is_NOT_Valid{}))
    {
        return;
    }
    const auto EntityScriptClass = _ReplicationData_EntityScript.Get_EntityScriptClass();
    const auto SpawnParams = _ReplicationData_EntityScript.Get_SpawnParams();
    const auto& OwningEntityDriver = _ReplicationData_EntityScript.Get_OwningEntityDriver();
    const auto IsSelfReferencing = OwningEntityDriver == this;

    auto* EntityScriptDefault = UCk_Utils_Object_UE::Get_ClassDefaultObject<UCk_EntityScript_UE>(EntityScriptClass);
    const auto IsActorBound = ck::IsValid(EntityScriptDefault) && EntityScriptDefault->Get_IsActorBound();

    auto* Bridge = static_cast<UCk_EntityBridge_ActorComponent_UE*>(nullptr);

    if (IsActorBound)
    {
        auto* BoundActor = _ReplicationData_EntityScript.Get_BoundActor().Get();

        // Not resolved on this client yet. The RepNotify fires again when the reference maps, the same
        // contract the replicated-objects guard above relies on.
        if (ck::Is_NOT_Valid(BoundActor))
        { return; }

        Bridge = UCk_Utils_EntityBridge_UE::TryGet_Bridge(BoundActor);

        CK_ENSURE_IF_NOT(ck::IsValid(Bridge),
            TEXT("Replicated actor-bound EntityScript [{}] arrived for Actor [{}], which has no Ck Entity Bridge. "
                 "Its Entity cannot be constructed on this client."),
            EntityScriptClass, BoundActor)
        {
            UCk_Utils_EntityLifetime_UE::Request_DestroyEntity(_AssociatedEntity);
            return;
        }
    }

    _AssociatedEntity.AddOrGet<ck::FFragment_IncomingReplicationDriver>()._Driver = this;
    if (NOT IsSelfReferencing)
    {
        if (ck::Is_NOT_Valid(OwningEntityDriver))
        {
            DoUnpark();
            DoReport_UnresolvedOwningEntityDriver();
            return;
        }

        const auto OwningEntity = OwningEntityDriver->Get_AssociatedEntity();

        if (ck::Is_NOT_Valid(OwningEntity))
        {
            // NOT a wait: a client driver's _AssociatedEntity never recovers, so an owner without one never
            // commits and never resumes this child entity-script. See the ctor no-world warning.
            ck::ecs::Warning(TEXT("Replicated child entity-script driver [{}] cannot construct: owner driver [{}] has no "
                "valid associated entity and will never commit. Child parked on an owner that never resumes it."),
                this, OwningEntityDriver);
            OwningEntityDriver->_PendingChildEntityConstructions.AddUnique(this);
            return;
        }

        if (Get_IsUncommittedOwningEntityDriver(OwningEntityDriver))
        {
            DoPark_OnOwningEntityDriver(OwningEntityDriver, ECk_EntityReplicationDriver_DataKind::EntityScript);
            return;
        }

        DoCommit_Construction(ECk_EntityReplicationDriver_DataKind::EntityScript);
        UCk_Utils_EntityLifetime_UE::Request_SetupEntityWithLifetimeOwner(_AssociatedEntity, OwningEntity);
    }
    else
    {
        DoCommit_Construction(ECk_EntityReplicationDriver_DataKind::EntityScript);
        const auto TransientEntity = UCk_Utils_EcsWorld_Subsystem_UE::Get_TransientEntity(GetWorld());
        UCk_Utils_EntityLifetime_UE::Request_SetupEntityWithLifetimeOwner(_AssociatedEntity, TransientEntity);
    }

    // Re-home the ContextOwner: the setup call above inherited it from the lifetime owner. An unset
    // override means the authority resolved the entity as its own ContextOwner, so map it back to self.
    if (const auto& ContextOwnerOverride = _ReplicationData_EntityScript.Get_ContextOwnerOverride();
        ck::IsValid(ContextOwnerOverride))
    { UCk_Utils_ContextOwner_UE::Request_Override(_AssociatedEntity, ContextOwnerOverride, {}); }
    else
    { UCk_Utils_ContextOwner_UE::Request_OverrideToSelf(_AssociatedEntity, {}); }

    // The ownership chain may not resolve to a World yet on clients, so Get_WorldForEntity is given
    // one directly rather than having to walk it.
    _AssociatedEntity.AddOrGet<TWeakObjectPtr<UWorld>>(GetWorld());

    auto ThisAsWeakPtr = TWeakObjectPtr<ThisType>{this};
    const auto OnConstructionFinished = [ThisAsWeakPtr](FCk_Handle InHandle)
    {
        InHandle.Try_Remove<ck::FTag_EntityReplicationDriver_AwaitingConstruction>();

        if (ck::Is_NOT_Valid(ThisAsWeakPtr))
        { return; }

        UCk_Utils_ReplicatedObjects_UE::Add(ThisAsWeakPtr->_AssociatedEntity, FCk_ReplicatedObjects{}.
            Set_ReplicatedObjects(FCk_ReplicatedObjects::ToStrong(ThisAsWeakPtr->_ReplicationData_EntityScript.Get_ReplicatedObjectsData().Get_Objects())));

        // --------------------------------------------------------------------------------------------------------------------
        // Make sure to call this on "self" since the # of dependent rep driver include "self" as well
        ThisAsWeakPtr->DoAdd_SyncedDependentReplicationDriver();

        if (UCk_Utils_Net_UE::Get_Replication(InHandle) == ECk_Replication::Replicates)
        {
            if (UCk_Utils_EntityReplicationDriver_UE::Get_IsReplicationCompleteAllDependents(InHandle))
            {
                InHandle.Add<ck::FTag_EntityReplicationDriver_FireOnDependentReplicationComplete>();
            }
        }

        // A Replicated Entity built from inside the OwningEntity's ConstructionScript is a dependent of it
        if (NOT ThisAsWeakPtr->_ReplicationData_EntityScript.Get_IsOwningEntityDriverDependentOnThis())
        { return; }

        const auto& CurrentOwningEntityDriver = ThisAsWeakPtr->_ReplicationData_EntityScript.Get_OwningEntityDriver();

        // Its destroy can reach this client before the rewrite that clears the flag: no count is left to sync
        if (ck::Is_NOT_Valid(CurrentOwningEntityDriver))
        { return; }

        ThisAsWeakPtr->DoTryAdd_SyncedDependentOf(CurrentOwningEntityDriver);
    };

    const auto ReplicaConnectionSettings = FCk_Net_ConnectionSettings
    {
        ECk_Replication::Replicates,
        ECk_Net_NetModeType::Client,
        ECk_Net_EntityNetRole::Proxy
    };

    if (IsActorBound)
    {
        UCk_Utils_Net_UE::Add(_AssociatedEntity, ReplicaConnectionSettings);
        UCk_Utils_EntityScript_UE::Add_ForBridge(_AssociatedEntity, EntityScriptDefault, SpawnParams, Bridge, OnConstructionFinished);
        _AssociatedEntity._ReplicationDriver = this;
        return;
    }

    UCk_Utils_EntityScript_UE::Add(_AssociatedEntity, EntityScriptClass, SpawnParams, OnConstructionFinished);

    _AssociatedEntity._ReplicationDriver = this;

    UCk_Utils_Net_UE::Add(_AssociatedEntity, ReplicaConnectionSettings);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoOnRep_ReplicationData_Ability()
    -> void
{
    if (_ReplicationDataKind != ECk_EntityReplicationDriver_DataKind::None)
    {
        DoReparent_ToOwningEntityDriver();
        return;
    }

    if (ck::Is_NOT_Valid(_AssociatedEntity)) { return; }

    // wait for the data to be fully replicated
    if (ck::Is_NOT_Valid(_ReplicationData_Ability.Get_AbilityScriptClass()))
    { return; }

    if ([[maybe_unused]] const auto ShouldSkipIfAllObjectsAreNotYetResolved =
        AnyOf(_ReplicationData_Ability.Get_ReplicatedObjectsData().Get_Objects(), ck::algo::Is_NOT_Valid{}))
    { return; }

    // --------------------------------------------------------------------------------------------------------------------

    const auto& OwningEntityDriver = _ReplicationData_Ability.Get_OwningEntityDriver();

    if (ck::Is_NOT_Valid(OwningEntityDriver))
    {
        DoUnpark();
        DoReport_UnresolvedOwningEntityDriver();
        return;
    }

    const auto OwningEntity = OwningEntityDriver == this
        ? UCk_Utils_EcsWorld_Subsystem_UE::Get_TransientEntity(GetWorld())
        : OwningEntityDriver->Get_AssociatedEntity();

    if (ck::Is_NOT_Valid(OwningEntity))
    {
        // NOT a wait: a client driver's _AssociatedEntity never recovers, so an owner without one never
        // commits and never resumes this child ability. See the ctor no-world warning.
        ck::ecs::Warning(TEXT("Replicated child ability driver [{}] cannot construct: owner driver [{}] has no valid "
            "associated entity and will never commit. Child parked on an owner that never resumes it."),
            this, OwningEntityDriver);
        OwningEntityDriver->_PendingChildEntityConstructions.AddUnique(this);
        return;
    }

    if (Get_IsUncommittedOwningEntityDriver(OwningEntityDriver))
    {
        DoPark_OnOwningEntityDriver(OwningEntityDriver, ECk_EntityReplicationDriver_DataKind::Ability);
        return;
    }

    ck::ecs::Verbose(TEXT("Adding Ability [{}] to [{}] with Owning Entity [{}] on Client [{}].{}"),
        _ReplicationData_Ability.Get_AbilityScriptClass(), Get_AssociatedEntity(), OwningEntity,
        GetWorld()->GetFirstLocalPlayerFromController(), this);

    // --------------------------------------------------------------------------------------------------------------------

    _AssociatedEntity.AddOrGet<ck::FFragment_IncomingReplicationDriver>()._Driver = this;
    DoCommit_Construction(ECk_EntityReplicationDriver_DataKind::Ability);

    _AssociatedEntity._ReplicationDriver = this;

    UCk_Utils_EntityLifetime_UE::Request_SetupEntityWithLifetimeOwner(_AssociatedEntity, OwningEntity);

    UCk_Utils_Net_UE::Add(_AssociatedEntity, FCk_Net_ConnectionSettings
    {
        ECk_Replication::Replicates,
        ECk_Net_NetModeType::Client,
        ECk_Net_EntityNetRole::Proxy
    });

    // Handed to the Ability Processor for construction, which removes it once the Entity is built
    _AssociatedEntity.Add<FCk_EntityReplicationDriver_AbilityData>(_ReplicationData_Ability);

    UCk_Utils_ReplicatedObjects_UE::Add(_AssociatedEntity, FCk_ReplicatedObjects{}.
        Set_ReplicatedObjects(FCk_ReplicatedObjects::ToStrong(_ReplicationData_Ability.Get_ReplicatedObjectsData().Get_Objects())));

    // --------------------------------------------------------------------------------------------------------------------

    // The #SyncedDrivers count is deliberately NOT incremented here — FProcessor_AbilityOwner_HandleRequests
    // does it once the replicated ability exists. Incrementing now fires ReplicationComplete before an
    // extension-added ability's features exist, and manipulating them then fails.
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    OnRep_ExpectedNumberOfDependentReplicationDrivers() const
    -> void
{
    if (_NumSyncedDependentReplicationDrivers == Get_ExpectedNumberOfDependentReplicationDrivers())
    {
        auto AssociatedEntity = Get_AssociatedEntity();
        AssociatedEntity.AddOrGet<ck::FTag_EntityReplicationDriver_FireOnDependentReplicationComplete>();
    }
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoAdd_SyncedDependentReplicationDriver()
    -> void
{
    ++_NumSyncedDependentReplicationDrivers;

    CK_ENSURE_IF_NOT(_NumSyncedDependentReplicationDrivers <= _ExpectedNumberOfDependentReplicationDrivers,
        TEXT("The number of Synced Dependent Replication Drivers [{}] is greater than the expected amount of [{}] on Associated Entity [{}]. This is likely due to faulty logic."),
        _NumSyncedDependentReplicationDrivers,
        _ExpectedNumberOfDependentReplicationDrivers,
        Get_AssociatedEntity())
    { return; }

    if (_ExpectedNumberOfDependentReplicationDrivers == _NumSyncedDependentReplicationDrivers)
    {
        auto AssociatedEntity = Get_AssociatedEntity();
        AssociatedEntity.AddOrGet<ck::FTag_EntityReplicationDriver_FireOnDependentReplicationComplete>();
    }
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoRemove_SyncedDependentReplicationDriver()
    -> void
{
    CK_ENSURE_IF_NOT(_NumSyncedDependentReplicationDrivers > 0,
        TEXT("Removing a Synced Dependent Replication Driver from Associated Entity [{}] which has none. This is likely "
            "due to faulty logic."), Get_AssociatedEntity())
    { return; }

    --_NumSyncedDependentReplicationDrivers;
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoAdd_SyncedDependentOf(
        UCk_Fragment_EntityReplicationDriver_Rep* InOwningEntityDriver)
    -> void
{
    InOwningEntityDriver->DoAdd_SyncedDependentReplicationDriver();
    _SyncedOwningEntityDriver = InOwningEntityDriver;
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoTryAdd_SyncedDependentOf(
        UCk_Fragment_EntityReplicationDriver_Rep* InOwningEntityDriver)
    -> void
{
    if (_SyncedOwningEntityDriver.Get() == InOwningEntityDriver)
    { return; }

    DoAdd_SyncedDependentOf(InOwningEntityDriver);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoCommit_Construction(
        ECk_EntityReplicationDriver_DataKind InDataKind)
    -> void
{
    DoUnpark();

    _ReplicationDataKind = InDataKind;
    _AssociatedEntity.Add<ck::FFragment_EntityReplicationDriver_Replica>(TWeakObjectPtr<ThisType>{this});

    if (InDataKind != ECk_EntityReplicationDriver_DataKind::EntityScript)
    { _AssociatedEntity.Try_Remove<ck::FTag_EntityReplicationDriver_AwaitingConstruction>(); }
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoReport_UnresolvedOwningEntityDriver()
    -> void
{
    // A plain wait: Iris notifies again when an unresolved object reference maps, and an owner hosted on another
    // root may arrive after this driver.
    if (_HasReportedUnresolvedOwningEntityDriver)
    { return; }

    _HasReportedUnresolvedOwningEntityDriver = true;
    ck::ecs::Log(TEXT("Replicated driver [{}] is waiting for its OwningEntityDriver to resolve before constructing "
        "Entity [{}]."), this, _AssociatedEntity);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Get_IsUncommittedOwningEntityDriver(
        const UCk_Fragment_EntityReplicationDriver_Rep* InOwningEntityDriver) const
    -> bool
{
    return InOwningEntityDriver != this
        && InOwningEntityDriver->_ReplicationDataKind == ECk_EntityReplicationDriver_DataKind::None;
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Get_ConstructionHoldReason() const
    -> FString
{
    if (_ReplicationDataKind != ECk_EntityReplicationDriver_DataKind::None)
    { return TEXT("it has committed"); }

    if (ck::Is_NOT_Valid(_AssociatedEntity))
    { return TEXT("it has no associated entity"); }

    const auto Get_OwnerHoldReason = [this](const UCk_Fragment_EntityReplicationDriver_Rep* InOwningEntityDriver) -> FString
    {
        if (ck::Is_NOT_Valid(InOwningEntityDriver))
        { return TEXT("its own owner driver is unresolved"); }

        if (Get_IsUncommittedOwningEntityDriver(InOwningEntityDriver))
        { return ck::Format_UE(TEXT("its own owner driver [{}] has not committed"), InOwningEntityDriver); }

        return TEXT("its replication data has arrived and its notify has not run yet");
    };

    if (NOT _ReplicationData.Get_ConstructionInfos().IsEmpty())
    {
        if (AnyOf(_ReplicationData.Get_ReplicatedObjectsData().Get_Objects(), ck::algo::Is_NOT_Valid{}))
        { return TEXT("a replicated object is unresolved"); }

        return Get_OwnerHoldReason(_ReplicationData.Get_OwningEntityDriver());
    }

    if (const auto EntityScriptClass = _ReplicationData_EntityScript.Get_EntityScriptClass();
        ck::IsValid(EntityScriptClass))
    {
        if (AnyOf(_ReplicationData_EntityScript.Get_ReplicatedObjectsData().Get_Objects(), ck::algo::Is_NOT_Valid{}))
        { return TEXT("a replicated object is unresolved"); }

        if (const auto* EntityScriptDefault = UCk_Utils_Object_UE::Get_ClassDefaultObject<UCk_EntityScript_UE>(EntityScriptClass);
            ck::IsValid(EntityScriptDefault) && EntityScriptDefault->Get_IsActorBound()
            && ck::Is_NOT_Valid(_ReplicationData_EntityScript.Get_BoundActor().Get()))
        { return TEXT("its bound actor is unresolved"); }

        return Get_OwnerHoldReason(_ReplicationData_EntityScript.Get_OwningEntityDriver());
    }

    if (ck::IsValid(_ReplicationData_Ability.Get_AbilityScriptClass()))
    {
        if (AnyOf(_ReplicationData_Ability.Get_ReplicatedObjectsData().Get_Objects(), ck::algo::Is_NOT_Valid{}))
        { return TEXT("a replicated object is unresolved"); }

        return Get_OwnerHoldReason(_ReplicationData_Ability.Get_OwningEntityDriver());
    }

    return TEXT("no replication data has arrived");
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoPark_OnOwningEntityDriver(
        UCk_Fragment_EntityReplicationDriver_Rep* InOwningEntityDriver,
        ECk_EntityReplicationDriver_DataKind InParkedFrom)
    -> void
{
    _ParkedFromKind = InParkedFrom;
    InOwningEntityDriver->_PendingChildEntityConstructions.AddUnique(this);

    if (_ParkedOnOwningEntityDriver.Get() == InOwningEntityDriver)
    { return; }

    _ParkedOnOwningEntityDriver = InOwningEntityDriver;

    _AssociatedEntity.Try_Remove<ck::FFragment_EntityReplicationDriver_AwaitingOwnerCommit>();
    _AssociatedEntity.Add<ck::FFragment_EntityReplicationDriver_AwaitingOwnerCommit>(TWeakObjectPtr<ThisType>{this});

    ck::ecs::Log(TEXT("Replicated driver [{}] waits for its owner driver to commit before it {} Entity [{}]: owner [{}], "
        "{}."), this,
        FString{_ReplicationDataKind == ECk_EntityReplicationDriver_DataKind::None ? TEXT("constructs") : TEXT("re-parents")},
        _AssociatedEntity, InOwningEntityDriver, InOwningEntityDriver->Get_ConstructionHoldReason());
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoUnpark()
    -> void
{
    _ParkedFromKind = ECk_EntityReplicationDriver_DataKind::None;
    _ParkedOnOwningEntityDriver.Reset();

    if (ck::IsValid(_AssociatedEntity))
    { _AssociatedEntity.Try_Remove<ck::FFragment_EntityReplicationDriver_AwaitingOwnerCommit>(); }
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoResume_ParkedChildren()
    -> void
{
    if (_ReplicationDataKind == ECk_EntityReplicationDriver_DataKind::None || _PendingChildEntityConstructions.IsEmpty())
    { return; }

    // Moved out first: a resumed child may park again, or resume children of its own
    const auto ParkedChildren = MoveTemp(_PendingChildEntityConstructions);
    _PendingChildEntityConstructions.Reset();

    for (const auto& Child : ParkedChildren)
    {
        if (ck::Is_NOT_Valid(Child) || ck::Is_NOT_Valid(Child->_AssociatedEntity))
        { continue; }

        if (Child->_ParkedOnOwningEntityDriver.Get() != this)
        { continue; }

        Child->DoResume_FromOwningEntityDriver();
    }
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoResume_FromOwningEntityDriver()
    -> void
{
    const auto ParkedFrom = _ParkedFromKind;
    DoUnpark();

    if (_ReplicationDataKind != ECk_EntityReplicationDriver_DataKind::None)
    {
        DoReparent_ToOwningEntityDriver();
        return;
    }

    switch (ParkedFrom)
    {
        case ECk_EntityReplicationDriver_DataKind::Entity:
        { OnRep_ReplicationData(); return; }
        case ECk_EntityReplicationDriver_DataKind::EntityScript:
        { OnRep_ReplicationData_EntityScript(); return; }
        case ECk_EntityReplicationDriver_DataKind::Ability:
        { OnRep_ReplicationData_Ability(); return; }
        case ECk_EntityReplicationDriver_DataKind::None:
        { return; }
    }
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoGet_IsDependentOfOwningEntityDriver() const
    -> bool
{
    switch (_ReplicationDataKind)
    {
        case ECk_EntityReplicationDriver_DataKind::Entity:
        { return _ReplicationData.Get_IsOwningEntityDriverDependentOnThis(); }
        case ECk_EntityReplicationDriver_DataKind::EntityScript:
        { return _ReplicationData_EntityScript.Get_IsOwningEntityDriverDependentOnThis(); }
        case ECk_EntityReplicationDriver_DataKind::None:
        case ECk_EntityReplicationDriver_DataKind::Ability:
        { return false; }
    }

    return false;
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoReconcile_SyncedOwningEntityDriver()
    -> void
{
    if (_SyncedOwningEntityDriver.IsExplicitlyNull())
    { return; }

    auto* SyncedOwningEntityDriver = _SyncedOwningEntityDriver.Get();

    if (ck::IsValid(SyncedOwningEntityDriver)
        && DoGet_IsDependentOfOwningEntityDriver()
        && Get_OwningEntityDriver() == SyncedOwningEntityDriver)
    { return; }

    // The server lowered that owner's expected count when it published the change, coalesced or not
    if (ck::IsValid(SyncedOwningEntityDriver))
    { SyncedOwningEntityDriver->DoRemove_SyncedDependentReplicationDriver(); }

    _SyncedOwningEntityDriver.Reset();
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoReparent_ToOwningEntityDriver()
    -> void
{
    DoReconcile_SyncedOwningEntityDriver();

    auto* OwningEntityDriver = Get_OwningEntityDriver();

    // Null on a client is unresolved, never the world: the entity keeps its current owner
    if (ck::Is_NOT_Valid(OwningEntityDriver))
    {
        DoUnpark();
        return;
    }

    if (ck::Is_NOT_Valid(_AssociatedEntity))
    { return; }

    CK_ENSURE_IF_NOT(_AssociatedEntity.Has<ck::FFragment_LifetimeOwner>(),
        TEXT("Replicated Entity [{}] was constructed by its ReplicationDriver but has NO LifetimeOwner. Unable to "
            "follow the published owner.{}"), _AssociatedEntity, ck::Context(this))
    { return; }

    if (Get_IsUncommittedOwningEntityDriver(OwningEntityDriver))
    {
        DoPark_OnOwningEntityDriver(OwningEntityDriver, _ReplicationDataKind);
        return;
    }

    DoUnpark();

    // A re-created owner driver (back in relevancy) expects this child again; a still-constructing child counts itself when it finishes
    if (OwningEntityDriver != this && DoGet_IsDependentOfOwningEntityDriver()
        && NOT _AssociatedEntity.Has<ck::FTag_EntityReplicationDriver_AwaitingConstruction>())
    { DoTryAdd_SyncedDependentOf(OwningEntityDriver); }

    const auto NewLifetimeOwner = OwningEntityDriver == this
        ? UCk_Utils_EntityLifetime_UE::Get_TransientEntity(_AssociatedEntity)
        : OwningEntityDriver->Get_AssociatedEntity();

    if (ck::Is_NOT_Valid(NewLifetimeOwner) || NewLifetimeOwner.Has<ck::FTag_DestroyEntity_Initiate>())
    { return; }

    if (NewLifetimeOwner == UCk_Utils_EntityLifetime_UE::Get_LifetimeOwner(_AssociatedEntity, ECk_PendingKill_Policy::IncludePendingKill))
    { return; }

    UCk_Utils_EntityLifetime_UE::Request_TransferLifetimeOwner(_AssociatedEntity, NewLifetimeOwner);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Get_OwningEntityDriver() const
    -> UCk_Fragment_EntityReplicationDriver_Rep*
{
    switch (_ReplicationDataKind)
    {
        case ECk_EntityReplicationDriver_DataKind::None:
        { return {}; }
        case ECk_EntityReplicationDriver_DataKind::Entity:
        { return _ReplicationData.Get_OwningEntityDriver().Get(); }
        case ECk_EntityReplicationDriver_DataKind::EntityScript:
        { return _ReplicationData_EntityScript.Get_OwningEntityDriver().Get(); }
        case ECk_EntityReplicationDriver_DataKind::Ability:
        { return _ReplicationData_Ability.Get_OwningEntityDriver().Get(); }
    }

    return {};
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Get_HasPublishedReplicationData() const
    -> bool
{
    return _ReplicationDataKind != ECk_EntityReplicationDriver_DataKind::None;
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Request_PublishOwningEntityDriver(
        UCk_Fragment_EntityReplicationDriver_Rep* InOwningEntityDriver)
    -> void
{
    if (_ReplicationDataKind == ECk_EntityReplicationDriver_DataKind::None)
    { return; }

    CK_ENSURE_IF_NOT(ck::IsValid(InOwningEntityDriver),
        TEXT("Cannot publish an invalid OwningEntityDriver for Associated Entity [{}].{}"), Get_AssociatedEntity(), ck::Context(this))
    { return; }

    auto* PreviousOwningEntityDriver = Get_OwningEntityDriver();

    if (PreviousOwningEntityDriver == InOwningEntityDriver)
    { return; }

    // Counted by the owner's establishment walk only once that owner published; by the EntityScript bump always
    auto IsCountedByPreviousOwningEntityDriver = false;

    switch (_ReplicationDataKind)
    {
        case ECk_EntityReplicationDriver_DataKind::None:
        { return; }
        case ECk_EntityReplicationDriver_DataKind::Entity:
        {
            IsCountedByPreviousOwningEntityDriver = _ReplicationData.Get_IsOwningEntityDriverDependentOnThis()
                && ck::IsValid(PreviousOwningEntityDriver)
                && PreviousOwningEntityDriver->_ReplicationDataKind != ECk_EntityReplicationDriver_DataKind::None;
            _ReplicationData.Set_OwningEntityDriver(InOwningEntityDriver).Set_IsOwningEntityDriverDependentOnThis(false);
            MARK_PROPERTY_DIRTY_FROM_NAME(ThisType, _ReplicationData, this);
            break;
        }
        case ECk_EntityReplicationDriver_DataKind::EntityScript:
        {
            IsCountedByPreviousOwningEntityDriver = _ReplicationData_EntityScript.Get_IsOwningEntityDriverDependentOnThis();
            _ReplicationData_EntityScript.Set_OwningEntityDriver(InOwningEntityDriver).Set_IsOwningEntityDriverDependentOnThis(false);
            MARK_PROPERTY_DIRTY_FROM_NAME(ThisType, _ReplicationData_EntityScript, this);
            break;
        }
        case ECk_EntityReplicationDriver_DataKind::Ability:
        {
            _ReplicationData_Ability.Set_OwningEntityDriver(InOwningEntityDriver);
            MARK_PROPERTY_DIRTY_FROM_NAME(ThisType, _ReplicationData_Ability, this);
            break;
        }
    }

    if (NOT IsCountedByPreviousOwningEntityDriver)
    { return; }

    if (ck::Is_NOT_Valid(PreviousOwningEntityDriver))
    { return; }

    const auto PreviousExpected = PreviousOwningEntityDriver->Get_ExpectedNumberOfDependentReplicationDrivers();

    CK_ENSURE_IF_NOT(PreviousExpected > 0,
        TEXT("Associated Entity [{}] was counted by [{}], whose expected number of Dependent Replication Drivers is "
            "already [{}]. This is likely due to faulty logic."),
        Get_AssociatedEntity(), PreviousOwningEntityDriver->Get_AssociatedEntity(), PreviousExpected)
    { return; }

    PreviousOwningEntityDriver->Set_ExpectedNumberOfDependentReplicationDrivers(PreviousExpected - 1);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Set_ReplicationData(
        const FCk_EntityReplicationDriver_ReplicationData& InReplicationData)
    -> void
{
    _ReplicationData = InReplicationData;
    _ReplicationDataKind = ECk_EntityReplicationDriver_DataKind::Entity;
    MARK_PROPERTY_DIRTY_FROM_NAME(ThisType, _ReplicationData, this);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Set_ReplicationData_EntityScript(
        const FCk_EntityReplicationDriver_ReplicationData_EntityScript& InReplicationData)
    -> void
{
    _ReplicationData_EntityScript = InReplicationData;
    _ReplicationDataKind = ECk_EntityReplicationDriver_DataKind::EntityScript;
    MARK_PROPERTY_DIRTY_FROM_NAME(ThisType, _ReplicationData_EntityScript, this);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Set_ReplicationData_Ability(
        const FCk_EntityReplicationDriver_AbilityData& InReplicationData)
    -> void
{
    _ReplicationData_Ability = InReplicationData;
    _ReplicationDataKind = ECk_EntityReplicationDriver_DataKind::Ability;
    MARK_PROPERTY_DIRTY_FROM_NAME(ThisType, _ReplicationData_Ability, this);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Set_ExpectedNumberOfDependentReplicationDrivers(
        int32 InNumOfDependents)
    -> void
{
    CK_ENSURE_IF_NOT(GetWorld()->GetNetMode() != NM_Client,
        TEXT("Setting the ExpectedNumberOfDependentReplicationDrivers is only allowed on the Server.{}"), ck::Context(this))
    { return; }

    _ExpectedNumberOfDependentReplicationDrivers = InNumOfDependents;
    MARK_PROPERTY_DIRTY_FROM_NAME(ThisType, _ExpectedNumberOfDependentReplicationDrivers, this);
}

// --------------------------------------------------------------------------------------------------------------------
// Generic Fragment Container

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    MarkFragmentDirty(
        FCk_ReplicatedFragmentEntry& InEntry)
    -> void
{
    _Fragments.MarkItemDirty(InEntry);
    MARK_PROPERTY_DIRTY_FROM_NAME(ThisType, _Fragments, this);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    FindEntry(
        const UScriptStruct* InType)
    -> FCk_ReplicatedFragmentEntry*
{
    return _Fragments._Items.FindByPredicate([InType](const FCk_ReplicatedFragmentEntry& InEntry)
    {
        return InEntry.Data.GetScriptStruct() == InType;
    });
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    SetFragmentData_Runtime(
        const FInstancedStruct& InData)
    -> int32
{
    if (auto* Entry = FindEntry(InData.GetScriptStruct()))
    {
        Entry->Data = InData;
        MarkFragmentDirty(*Entry);
        return _Fragments._Items.IndexOfByPredicate([Entry](const FCk_ReplicatedFragmentEntry& InEntry)
        {
            return &InEntry == Entry;
        });
    }

    auto& NewEntry = _Fragments._Items.AddDefaulted_GetRef();
    NewEntry.Data = InData;
    MarkFragmentDirty(NewEntry);

    return _Fragments._Items.Num() - 1;
}

// --------------------------------------------------------------------------------------------------------------------

namespace ck::entity_relay
{
    namespace
    {
        auto
            Get_Handlers()
            -> TMap<const UScriptStruct*, FHandler>&
        {
            static TMap<const UScriptStruct*, FHandler> Handlers;
            return Handlers;
        }
    }

    auto
        Register(
            const UScriptStruct* InMessageStruct,
            FHandler InHandler)
        -> void
    {
        CK_ENSURE_IF_NOT(InMessageStruct != nullptr, TEXT("Cannot register an entity relay handler without a message struct"))
        { return; }

        CK_ENSURE_IF_NOT(NOT Get_Handlers().Contains(InMessageStruct),
            TEXT("Entity relay message [{}] already has a handler; the first one is kept"), InMessageStruct->GetName())
        { return; }

        Get_Handlers().Add(InMessageStruct, MoveTemp(InHandler));
    }

    auto
        Unregister(
            const UScriptStruct* InMessageStruct)
        -> void
    {
        Get_Handlers().Remove(InMessageStruct);
    }

    auto
        Get_Target(
            const FCk_Handle& InEntity)
        -> FTarget
    {
        if (ck::Is_NOT_Valid(InEntity) || NOT InEntity.Has<TObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep>>())
        { return {}; }

        auto* Driver = InEntity.Get<TObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep>>().Get();
        if (ck::Is_NOT_Valid(Driver))
        { return {}; }

#if UE_WITH_IRIS
        auto* World = Driver->GetWorld();
        if (ck::Is_NOT_Valid(World))
        { return {}; }

        auto* NetDriver = World->GetNetDriver();
        if (ck::Is_NOT_Valid(NetDriver) || NOT NetDriver->IsUsingIrisReplication())
        { return {}; }

        if (NOT UE::Net::FReplicationSystemUtil::GetNetHandle(Driver).IsValid())
        { return FTarget{ERoute::DriverNotReplicating, Driver}; }

        return FTarget{ERoute::Driver, Driver};
#else
        return {};
#endif
    }
}

// --------------------------------------------------------------------------------------------------------------------

namespace ck::replication_host
{
    auto
        Get_Provider()
        -> FProvider&
    {
        static FProvider Provider;
        return Provider;
    }

    auto
        Register(
            FProvider InProvider)
        -> void
    {
        CK_ENSURE_IF_NOT(static_cast<bool>(InProvider), TEXT("Cannot register an empty replication host provider"))
        { return; }

        CK_ENSURE_IF_NOT(NOT static_cast<bool>(Get_Provider()),
            TEXT("A replication host provider is already registered; the first one is kept"))
        { return; }

        Get_Provider() = MoveTemp(InProvider);
    }

    auto
        Unregister()
        -> void
    {
        Get_Provider().Reset();
    }

    auto
        Exchange(
            FProvider InProvider)
        -> FProvider
    {
        auto Previous = MoveTemp(Get_Provider());
        Get_Provider() = MoveTemp(InProvider);
        return Previous;
    }

    auto
        TryGet_ProvidedHost(
            const FCk_Handle& InOwner,
            const TArray<FCk_EntityReplicationDriver_Spec>& InSpecs)
        -> AActor*
    {
        if (NOT static_cast<bool>(Get_Provider()))
        { return {}; }

        return Get_Provider()(InOwner, InSpecs);
    }
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Multicast_RelayToEntity_Implementation(
        const FInstancedStruct& InMessage)
    -> void
{
    DoRelayToEntity(InMessage);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    Multicast_RelayToEntity_Reliable_Implementation(
        const FInstancedStruct& InMessage)
    -> void
{
    DoRelayToEntity(InMessage);
}

auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    DoRelayToEntity(
        const FInstancedStruct& InMessage) const
    -> void
{
    const auto* Handler = ck::entity_relay::Get_Handlers().Find(InMessage.GetScriptStruct());
    if (Handler == nullptr)
    {
        ck::ecs::Warning(TEXT("Driver [{}] got a relay message of [{}] that no module handles; dropped"),
            GetPathName(), GetNameSafe(InMessage.GetScriptStruct()));
        return;
    }

    if (ck::Is_NOT_Valid(_AssociatedEntity))
    {
        ck::ecs::Warning(TEXT("Driver [{}] got a relay message of [{}] with no entity; dropped"),
            GetPathName(), GetNameSafe(InMessage.GetScriptStruct()));
        return;
    }

    (*Handler)(this, _AssociatedEntity, InMessage);
}

// --------------------------------------------------------------------------------------------------------------------
