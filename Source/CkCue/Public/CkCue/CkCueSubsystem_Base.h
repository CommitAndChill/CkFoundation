#pragma once

#include "CkCue_EntityScript.h"
#include "CkCueRelay_Actor.h"

#include "CkActorRelay/CkActorRelay_GroupSubsystem.h"
#include "CkEcs/EntityScript/CkEntityScript_Fragment_Data.h"

#include <Subsystems/EngineSubsystem.h>
#include <GameFramework/GameModeBase.h>

#include "CkCueSubsystem_Base.generated.h"

// --------------------------------------------------------------------------------------------------------------------

UENUM(BlueprintType)
enum class ECk_Cue_ReliabilityPolicy : uint8
{
    Unreliable,
    Reliable
};

CK_DEFINE_CUSTOM_FORMATTER_ENUM(ECk_Cue_ReliabilityPolicy);

// --------------------------------------------------------------------------------------------------------------------

UENUM(BlueprintType)
enum class ECk_Cue_MulticastPolicy : uint8
{
    ServerAndAllClients,
    ServerAndOtherClients,
    OtherClientsOnly,
    ServerOnly,
    ServerAndSelf,
    LocalOnly
};

CK_DEFINE_CUSTOM_FORMATTER_ENUM(ECk_Cue_MulticastPolicy);

// --------------------------------------------------------------------------------------------------------------------

UENUM(BlueprintType)
enum class ECk_Cue_DedicatedServerPolicy : uint8
{
    CosmeticOnly,
    GameplayRelevant
};

CK_DEFINE_CUSTOM_FORMATTER_ENUM(ECk_Cue_DedicatedServerPolicy);

// --------------------------------------------------------------------------------------------------------------------

UCLASS(Abstract)
class CKCUE_API UCk_CueExecutor_Subsystem_Base_UE : public UCk_ActorRelay_Group_Subsystem_Base_UE
{
    GENERATED_BODY()

    friend class ACk_CueRelay_UE;

public:
    CK_GENERATED_BODY(UCk_CueExecutor_Subsystem_Base_UE);

public:
    auto Initialize(FSubsystemCollectionBase& InCollection) -> void override;
    auto Deinitialize() -> void override;

    UFUNCTION(BlueprintCallable)
    FCk_Handle_PendingEntityScript Request_ExecuteCue_Transient(
        UPARAM(meta = (Categories = "Cue")) FGameplayTag InCueName,
        FInstancedStruct InSpawnParams,
        ECk_Cue_ReliabilityPolicy InReliability = ECk_Cue_ReliabilityPolicy::Unreliable,
        ECk_Cue_MulticastPolicy InMulticastPolicy = ECk_Cue_MulticastPolicy::ServerAndAllClients);

    // Reliable server command. No caller-supplied owner; requires a cue opt-in.
    // Listen-server/standalone calls derive the locally controlled player's pawn.
    UFUNCTION(BlueprintCallable, Category = "Ck|Cue")
    void Request_ExecuteCue_AsOwningPlayer(
        FGameplayTag InCueName,
        FInstancedStruct InSpawnParams);

    UFUNCTION(BlueprintCallable)
    FCk_Handle_PendingEntityScript Request_ExecuteCue(
        const FCk_Handle& InOwnerEntity,
        UPARAM(meta = (Categories = "Cue")) FGameplayTag InCueName,
        FInstancedStruct InSpawnParams,
        ECk_Cue_ReliabilityPolicy InReliability = ECk_Cue_ReliabilityPolicy::Unreliable,
        ECk_Cue_MulticastPolicy InMulticastPolicy = ECk_Cue_MulticastPolicy::ServerAndAllClients);

// --------------------------------------------------------------------------------------------------------------------

public:
    auto Get_ActorClass() const -> TSubclassOf<ACk_ActorRelay_UE> override;

// --------------------------------------------------------------------------------------------------------------------

public:
    virtual auto Get_CueSubsystemClass() const -> TSubclassOf<class UCk_CueSubsystem_Base_UE>
    CK_PURE_VIRTUAL(UCk_CueExecutor_Subsystem_Base_UE::Get_CueSubsystemClass, return {});

    virtual auto Get_DedicatedServerPolicy() const -> ECk_Cue_DedicatedServerPolicy
    CK_PURE_VIRTUAL(UCk_CueExecutor_Subsystem_Base_UE::Get_DedicatedServerPolicy, return ECk_Cue_DedicatedServerPolicy::CosmeticOnly);

private:
    enum class EPendingCueKind : uint8
    {
        Owned,
        Ownerless,
        // Sent by Request_ExecuteCue_AsOwningPlayer: always reliable and host-only, so the two policies are unused.
        OwningPlayer
    };

    struct FCk_PendingCueRequest
    {
        CK_GENERATED_BODY(FCk_PendingCueRequest);

        EPendingCueKind Kind;
        FCk_Handle OwnerEntity;
        FGameplayTag CueName;
        FInstancedStruct SpawnParams;
        ECk_Cue_ReliabilityPolicy Reliability;
        ECk_Cue_MulticastPolicy MulticastPolicy;
        double TimeRequested = FPlatformTime::Seconds();

    public:
        CK_DEFINE_CONSTRUCTOR(FCk_PendingCueRequest, Kind, OwnerEntity, CueName, SpawnParams, Reliability, MulticastPolicy);
    };

private:
    // True while cues must wait in _PendingCues: no relay yet, or earlier cues are still in it.
    auto DoGet_MustCacheCue() const -> bool;
    auto DoCacheCue(FCk_PendingCueRequest InRequest) -> void;
    auto DoProcessPendingCues() -> void;
    auto DoCheckPendingCueTimeout(float InDeltaTime) -> bool;
    auto DoAcquireCueRelay_ForClient_Async(TFunction<void(ACk_CueRelay_UE*)> InCallback) -> void;

private:
    TArray<FCk_PendingCueRequest> _PendingCues;
    FTSTicker::FDelegateHandle _PendingCueTimeoutTickerHandle;
};

// --------------------------------------------------------------------------------------------------------------------

class APlayerState;

// A host-multicast cue as it travels on its owner's replication driver (ck::entity_relay).
USTRUCT()
struct CKCUE_API FCk_Cue_RelayMessage
{
    GENERATED_BODY()

    UPROPERTY()
    TSubclassOf<UCk_CueExecutor_Subsystem_Base_UE> ExecutorClass;

    UPROPERTY()
    FGameplayTag CueName;

    UPROPERTY()
    FInstancedStruct SpawnParams;

    UPROPERTY()
    TWeakObjectPtr<APlayerState> ExcludedPlayerState;

    UPROPERTY()
    bool SkipServer = false;
};

// --------------------------------------------------------------------------------------------------------------------

UCLASS(Abstract)
class CKCUE_API UCk_CueSubsystem_Base_UE : public UEngineSubsystem
{
    GENERATED_BODY()

public:
    CK_GENERATED_BODY(UCk_CueSubsystem_Base_UE);

public:
    auto Initialize(FSubsystemCollectionBase& Collection) -> void override;
    auto Deinitialize() -> void override;

public:
    auto Request_PopulateAllCues() -> void;

public:
    virtual auto Get_CueBaseClass() const -> TSubclassOf<UCk_CueBase_EntityScript>
    CK_PURE_VIRTUAL(UCk_CueSubsystem_Base_UE::Get_CueBaseClass, return {});

private:
    auto DoOnEngineInitComplete() -> void;
    auto DoHandleAssetAddedDeleted(const FAssetData&) -> void;
    auto Request_ProcessAssetUpdate(const FAssetData& InAssetData) -> void;
    auto Request_PopulateBlueprintCues() -> void;
    auto DoHandleRenamed(const FAssetData&, const FString&) -> void;
    auto DoAssetUpdated(const FAssetData&) -> void;

public:
    auto Get_CueEntityScript(const FGameplayTag& InCueName) -> TSubclassOf<UCk_CueBase_EntityScript>;
    auto Get_DiscoveredCues() const -> const TMap<FGameplayTag, TSubclassOf<UCk_CueBase_EntityScript>>&;

private:
    auto DoExecutePopulateAllCues() -> void;
    auto Request_DeferredPopulateAllCues() -> void;
    auto DoTickDeferredDiscovery(float InDeltaTime) -> bool;

private:
    FTSTicker::FDelegateHandle _DiscoveryDeferralTickerHandle;
    int32 _DiscoveryDeferralFramesRemaining = 0;
    static constexpr int32 DISCOVERY_DEFERRAL_FRAMES = 60;

protected:
    UPROPERTY(Transient)
    TMap<FGameplayTag, TSubclassOf<UCk_CueBase_EntityScript>> _DiscoveredCues;
};

// --------------------------------------------------------------------------------------------------------------------

UCLASS(DisplayName = "CkSubsystem_GenericCueExecutor", NotBlueprintable, BlueprintType)
class CKCUE_API UCk_GenericCueExecutor_Subsystem_UE : public UCk_CueExecutor_Subsystem_Base_UE
{
    GENERATED_BODY()

public:
    CK_GENERATED_BODY(UCk_GenericCueExecutor_Subsystem_UE);

protected:
    auto Get_GroupTag() const -> FGameplayTag override;
    auto Get_CueSubsystemClass() const -> TSubclassOf<UCk_CueSubsystem_Base_UE> override;
    auto Get_DedicatedServerPolicy() const -> ECk_Cue_DedicatedServerPolicy override;
};

UCLASS(DisplayName = "CkSubsystem_GenericCue", NotBlueprintable, NotBlueprintType)
class CKCUE_API UCk_GenericCueSubsystem_UE : public UCk_CueSubsystem_Base_UE
{
    GENERATED_BODY()

public:
    CK_GENERATED_BODY(UCk_GenericCueSubsystem_UE);

protected:
    auto Get_CueBaseClass() const -> TSubclassOf<UCk_CueBase_EntityScript> override;
};
