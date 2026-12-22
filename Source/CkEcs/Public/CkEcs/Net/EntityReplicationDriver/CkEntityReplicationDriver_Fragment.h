#pragma once

#include "CkEcs/EntityConstructionScript/CkEntity_ConstructionScript.h"
#include "CkEcs/Fragments/ReplicatedObjects/CkReplicatedObjects_Fragment_Params.h"

#include "CkEcs/Net/EntityReplicationDriver/CkEntityReplicationDriver_Fragment_Data.h"
#include "CkEcs/Net/ReplicatedFragmentContainer/CkReplicatedFragmentContainer.h"

#include "CkEcs/Signal/CkSignal_Macros.h"

#include <StructUtils/InstancedStruct.h>

#include "CkEntityReplicationDriver_Fragment.generated.h"

// --------------------------------------------------------------------------------------------------------------------

namespace ck
{
    CK_DEFINE_SIGNAL_AND_UTILS_WITH_DELEGATE(
        CKECS_API,
        OnReplicationComplete,
        FCk_Delegate_EntityReplicationDriver_OnReplicationComplete,
        FCk_Handle);

    CK_DEFINE_SIGNAL_AND_UTILS_WITH_DELEGATE(
        CKECS_API,
        OnDependentsReplicationComplete,
        FCk_Delegate_EntityReplicationDriver_OnReplicationComplete,
        FCk_Handle);
}

// --------------------------------------------------------------------------------------------------------------------

class UCk_Utils_EntityReplicationDriver_UE;
class UCk_Fragment_EntityReplicationDriver_Rep;

namespace ck
{
    // Installed by the receiving driver before any user construction on its exact entity.
    struct FFragment_IncomingReplicationDriver
    {
        TWeakObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep> _Driver;
    };

    CK_DEFINE_ECS_TAG(FTag_EntityReplicationDriver_FireOnDependentReplicationComplete);

    // A client replica's entity from its driver's ctor until the driver commits it and, for an EntityScript, its
    // Construct has run: valid, but with no lifetime owner or world before that.
    CK_DEFINE_ECS_TAG(FTag_EntityReplicationDriver_AwaitingConstruction);

    // How long FireOnDependentReplicationComplete has been held by undrained fragments; past a threshold
    // the fire processor ensures LOUDLY naming the blocker, because an entry no dispatcher on this net
    // mode drains hangs every OnReplicationComplete consumer forever. Removed the moment the gate clears.
    class FProcessor_ReplicationDriver_FireOnDependentReplicationComplete;

    struct FFragment_RepDriver_FireGateStall
    {
    public:
        CK_GENERATED_BODY(FFragment_RepDriver_FireGateStall);

        friend class FProcessor_ReplicationDriver_FireOnDependentReplicationComplete;

    private:
        // WALL-clock stamp (FPlatformTime::Seconds) of the first gate-held tick; 0.0 while nothing is held. Wall
        // time because a snapshot load freezes game time for its whole duration — and the load is exactly when
        // this report matters, since a client's release from the hold waits on the replication this reports on.
        double _StalledSinceRealTimeSeconds = 0.0;
        bool  _Reported = false;

    public:
        CK_PROPERTY_GET(_StalledSinceRealTimeSeconds);
    };

    // --------------------------------------------------------------------------------------------------------------------

    struct FFragment_ReplicationDriver_Requests
    {
    public:
        CK_GENERATED_BODY(FFragment_ReplicationDriver_Requests);

    public:
        friend class FProcessor_ReplicationDriver_HandleRequests;
        friend class UCk_Utils_EntityReplicationDriver_UE;

    public:
        using RequestType = FCk_Request_ReplicationDriver_ReplicateEntity;
        using RequestList = TArray<RequestType>;

    private:
        RequestList _Requests;

    public:
        CK_PROPERTY_GET(_Requests);
    };

    // --------------------------------------------------------------------------------------------------------------------

    class FProcessor_AbilityOwner_HandleRequests;
    class FProcessor_ReplicatedFragments_Dispatch;
    class FProcessor_ReplicationDriver_ReportOwnerCommitWait;
}

// --------------------------------------------------------------------------------------------------------------------

enum class ECk_EntityReplicationDriver_DataKind : uint8
{
    None,
    Entity,
    EntityScript,
    Ability
};

// --------------------------------------------------------------------------------------------------------------------

// A message multicast on an entity's own replication driver cannot reach a machine before that entity's replica.
// A module registers one handler per message struct.
namespace ck::entity_relay
{
    using FHandler = TFunction<void(const UObject* InDriver, const FCk_Handle& InEntity, const FInstancedStruct& InMessage)>;

    enum class ERoute : uint8
    {
        NoDriver,
        DriverNotReplicating,
        Driver
    };

    struct FTarget
    {
        ERoute Route = ERoute::NoDriver;
        UCk_Fragment_EntityReplicationDriver_Rep* Driver = nullptr;
    };

    CKECS_API auto
    Register(
        const UScriptStruct* InMessageStruct,
        FHandler InHandler) -> void;

    CKECS_API auto
    Unregister(
        const UScriptStruct* InMessageStruct) -> void;

    CKECS_API auto
    Get_Target(
        const FCk_Handle& InEntity) -> FTarget;
}

// --------------------------------------------------------------------------------------------------------------------

// Asked by Request_TryBuildAndReplicate on the host before a definition-built entity gets its ReplicationDriver. A
// non-null Actor is pinned as the entity's replication host; null keeps the owner-derived host. One provider.
namespace ck::replication_host
{
    using FProvider = TFunction<AActor*(const FCk_Handle& InOwner, const TArray<FCk_EntityReplicationDriver_Spec>& InSpecs)>;

    CKECS_API auto
    Register(
        FProvider InProvider) -> void;

    CKECS_API auto
    Unregister() -> void;

    // Installs InProvider (empty allowed) and returns the one it replaced, for a test that restores it
    CKECS_API auto
    Exchange(
        FProvider InProvider) -> FProvider;

    CKECS_API auto
    TryGet_ProvidedHost(
        const FCk_Handle& InOwner,
        const TArray<FCk_EntityReplicationDriver_Spec>& InSpecs) -> AActor*;
}

// --------------------------------------------------------------------------------------------------------------------

// EntityScript replication pipeline (server spawn -> driver -> client OnRep -> FinishConstruction):
// see the "EntityScript replication pipeline" section of CkEcs/CLAUDE.md.

UCLASS(Blueprintable)
class CKECS_API UCk_Fragment_EntityReplicationDriver_Rep : public UCk_Ecs_ReplicatedObject_UE
{
    GENERATED_BODY()

public:
    CK_GENERATED_BODY_FRAGMENT_REP(UCk_Fragment_EntityReplicationDriver_Rep);

public:
    friend class ck::FProcessor_AbilityOwner_HandleRequests;
    friend class ck::FProcessor_ReplicatedFragments_Dispatch;
    friend class ck::FProcessor_ReplicationDriver_ReportOwnerCommitWait;

public:
    UCk_Fragment_EntityReplicationDriver_Rep(
        const FObjectInitializer&);

public:
    auto
    Get_IsReplicationCompleteOnAllDependents() const -> bool;

public:
    UFUNCTION(NetMulticast, Unreliable)
    void
    Multicast_RelayToEntity(
        const FInstancedStruct& InMessage);

    UFUNCTION(NetMulticast, Reliable)
    void
    Multicast_RelayToEntity_Reliable(
        const FInstancedStruct& InMessage);

private:
    auto
    DoRelayToEntity(
        const FInstancedStruct& InMessage) const -> void;

private:
    auto
    GetLifetimeReplicatedProps(
        TArray<FLifetimeProperty>& OutLifetimeProps) const -> void override;

public:
public:
    auto
    GetReplicatedCustomConditionState(
        FCustomPropertyConditionState& OutActiveState) const -> void override;

private:
    UFUNCTION()
    void
    OnRep_ReplicationData();

    UFUNCTION()
    void
    OnRep_ReplicationData_EntityScript();

    UFUNCTION()
    void
    OnRep_ReplicationData_Ability();

    UFUNCTION()
    void
    OnRep_ExpectedNumberOfDependentReplicationDrivers() const;

private:
    UPROPERTY(ReplicatedUsing = OnRep_ReplicationData)
    FCk_EntityReplicationDriver_ReplicationData _ReplicationData;

    UPROPERTY(ReplicatedUsing = OnRep_ReplicationData_EntityScript)
    FCk_EntityReplicationDriver_ReplicationData_EntityScript _ReplicationData_EntityScript;

    UPROPERTY(ReplicatedUsing = OnRep_ReplicationData_Ability)
    FCk_EntityReplicationDriver_AbilityData _ReplicationData_Ability;

    UPROPERTY(ReplicatedUsing = OnRep_ExpectedNumberOfDependentReplicationDrivers)
    int32 _ExpectedNumberOfDependentReplicationDrivers = 0;

    UPROPERTY(Transient)
    TArray<TObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep>> _PendingChildEntityConstructions;

private:
    auto
    DoOnRep_ReplicationData() -> void;

    auto
    DoOnRep_ReplicationData_EntityScript() -> void;

    auto
    DoOnRep_ReplicationData_Ability() -> void;

    auto
    Get_IsUncommittedOwningEntityDriver(
        const UCk_Fragment_EntityReplicationDriver_Rep* InOwningEntityDriver) const -> bool;

    auto
    Get_ConstructionHoldReason() const -> FString;

    auto
    DoPark_OnOwningEntityDriver(
        UCk_Fragment_EntityReplicationDriver_Rep* InOwningEntityDriver,
        ECk_EntityReplicationDriver_DataKind InParkedFrom) -> void;

    auto
    DoUnpark() -> void;

    auto
    DoResume_ParkedChildren() -> void;

    auto
    DoResume_FromOwningEntityDriver() -> void;

private:
    auto
    DoAdd_SyncedDependentReplicationDriver() -> void;

    auto
    DoRemove_SyncedDependentReplicationDriver() -> void;

    auto
    DoAdd_SyncedDependentOf(
        UCk_Fragment_EntityReplicationDriver_Rep* InOwningEntityDriver) -> void;

    auto
    DoTryAdd_SyncedDependentOf(
        UCk_Fragment_EntityReplicationDriver_Rep* InOwningEntityDriver) -> void;

    auto
    DoCommit_Construction(
        ECk_EntityReplicationDriver_DataKind InDataKind) -> void;

    auto
    DoReparent_ToOwningEntityDriver() -> void;

    auto
    DoReconcile_SyncedOwningEntityDriver() -> void;

    auto
    DoReport_UnresolvedOwningEntityDriver() -> void;

    auto
    DoGet_IsDependentOfOwningEntityDriver() const -> bool;

private:
    UPROPERTY(Transient)
    int32 _NumSyncedDependentReplicationDrivers = 0;

    // Host: the variant Set_ReplicationData* published. Client: the variant the entity was constructed from;
    // None until then.
    ECk_EntityReplicationDriver_DataKind _ReplicationDataKind = ECk_EntityReplicationDriver_DataKind::None;

    UPROPERTY(Transient)
    TWeakObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep> _SyncedOwningEntityDriver;

    bool _HasReportedUnresolvedOwningEntityDriver = false;

    // Client: the notify to re-run when the owner this driver is parked on commits
    ECk_EntityReplicationDriver_DataKind _ParkedFromKind = ECk_EntityReplicationDriver_DataKind::None;

    UPROPERTY(Transient)
    TWeakObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep> _ParkedOnOwningEntityDriver;

public:
    // This driver itself means the world; null means unpublished or, on a client, not resolved yet
    auto
    Get_OwningEntityDriver() const -> UCk_Fragment_EntityReplicationDriver_Rep*;

    auto
    Get_HasPublishedReplicationData() const -> bool;

    auto
    Request_PublishOwningEntityDriver(
        UCk_Fragment_EntityReplicationDriver_Rep* InOwningEntityDriver) -> void;

public:
    auto
    Set_ReplicationData(
        const FCk_EntityReplicationDriver_ReplicationData& InReplicationData) -> void;

    auto
    Set_ReplicationData_EntityScript(
        const FCk_EntityReplicationDriver_ReplicationData_EntityScript& InReplicationData) -> void;

    auto
    Set_ReplicationData_Ability(
        const FCk_EntityReplicationDriver_AbilityData& InReplicationData) -> void;

    auto
    Set_ExpectedNumberOfDependentReplicationDrivers(
        int32 InNumOfDependents) -> void;

public:
    // TODO: reduce the exposure of this variable
    CK_PROPERTY_GET(_ReplicationData);
    CK_PROPERTY_GET(_ReplicationData_EntityScript);
    CK_PROPERTY_GET(_ReplicationData_Ability);
    CK_PROPERTY_GET(_ExpectedNumberOfDependentReplicationDrivers);

public:
    // --- Generic fragment container (replicated via FFastArraySerializer) ---

    template<typename TDataStruct>
    auto
    SetFragmentData(
        const TDataStruct& InData) -> int32;

    // Runtime sibling of SetFragmentData<T> for payloads whose UScriptStruct is only known at runtime.
    // Keyed by Data.GetScriptStruct(), so each payload type gets its own entry as in the templated path.
    auto
    SetFragmentData_Runtime(
        const FInstancedStruct& InData) -> int32;

    auto
    FindEntry(
        const UScriptStruct* InType) -> FCk_ReplicatedFragmentEntry*;

    auto
    MarkFragmentDirty(
        FCk_ReplicatedFragmentEntry& InEntry) -> void;

protected:
    auto
    PostLink() -> void override;

private:
    UPROPERTY(Replicated)
    FCk_ReplicatedFragmentArray _Fragments;
};

// --------------------------------------------------------------------------------------------------------------------

template<typename TDataStruct>
auto
    UCk_Fragment_EntityReplicationDriver_Rep::
    SetFragmentData(
        const TDataStruct& InData)
    -> int32
{
    auto* Entry = FindEntry(TDataStruct::StaticStruct());

    if (Entry != nullptr)
    {
        Entry->Data.GetMutable<TDataStruct>() = InData;
        _Fragments.MarkItemDirty(*Entry);
        MARK_PROPERTY_DIRTY_FROM_NAME(ThisType, _Fragments, this);
        return _Fragments._Items.IndexOfByPredicate([Entry](const FCk_ReplicatedFragmentEntry& E) { return &E == Entry; });
    }

    auto& NewEntry = _Fragments._Items.AddDefaulted_GetRef();
    NewEntry.Data.InitializeAs<TDataStruct>(InData);
    _Fragments.MarkItemDirty(NewEntry);
    MARK_PROPERTY_DIRTY_FROM_NAME(ThisType, _Fragments, this);

    return _Fragments._Items.Num() - 1;
}

// --------------------------------------------------------------------------------------------------------------------

namespace ck
{
    // On a client, the entity this driver constructed: the driver's destroy is what destroys it, which is why a
    // client's lifetime cascade leaves it alive
    struct FFragment_EntityReplicationDriver_Replica
    {
    public:
        CK_GENERATED_BODY(FFragment_EntityReplicationDriver_Replica);

    private:
        TWeakObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep> _Driver;

    public:
        CK_PROPERTY_GET(_Driver);

        CK_DEFINE_CONSTRUCTORS(FFragment_EntityReplicationDriver_Replica, _Driver);
    };

    // On a client, the entity of a driver parked on an owner driver that has not committed yet
    struct FFragment_EntityReplicationDriver_AwaitingOwnerCommit
    {
    public:
        CK_GENERATED_BODY(FFragment_EntityReplicationDriver_AwaitingOwnerCommit);

        friend class FProcessor_ReplicationDriver_ReportOwnerCommitWait;

    private:
        TWeakObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep> _Driver;
        double _SecondsWaited = 0.0;
        bool _Reported = false;

    public:
        CK_PROPERTY_GET(_Driver);

        CK_DEFINE_CONSTRUCTORS(FFragment_EntityReplicationDriver_AwaitingOwnerCommit, _Driver);
    };
}

// --------------------------------------------------------------------------------------------------------------------
