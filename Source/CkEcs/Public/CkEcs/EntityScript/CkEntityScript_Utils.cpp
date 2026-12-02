#include "CkEntityScript_Utils.h"

#include "CkCore/Object/CkObject_Utils.h"
#include "CkCore/Reflection/CkReflection_Utils.h"
#include "CkCore/Validation/CkUntracedStructSafety.h"

#include "Misc/MTAccessDetector.h"

#include "CkEcs/EntityLifetime/CkEntityLifetime_Fragment.h" // ck::FTag_EntityJustCreated
#include "CkEcs/EntityLifetime/CkEntityLifetime_Utils.h"
#include "CkEcs/EntityScript/CkEntityScript.h"             // UCk_EntityScript_UE (complete type)
#include "CkEcs/EntityScript/CkEntityScript_Fragment.h"
#include "CkEcs/EntityScript/CkEntityScript_Fragment_Data.h"
#include "CkEcs/Handle/CkHandle_Utils.h"
#include "CkEcs/Registry/CkRegistry.h"
#include "CkEcs/Net/CkNet_Fragment.h"
#include "CkEcs/Net/CkNet_Utils.h"
#include "CkEcs/Net/EntityReplicationDriver/CkEntityReplicationDriver_Fragment.h"
#include "CkEcs/Net/EntityReplicationDriver/CkEntityReplicationDriver_Utils.h"
#include "CkEcs/EntityBridge/CkEntityBridge_Fragment_Data.h"
#include "CkEcs/CkEcsLog.h"                       // load-gate spawn suppression Warning
#include "CkEcs/Handle/CkDebugCallstack_Macros.h"
#include "CkEcs/Subsystem/CkEcsWorld_Subsystem.h" // load-gate + spawn-window queries
#include "CkEcs/Tag/CkTag_EditorOnly.h"

#include <Engine/BlueprintGeneratedClass.h>
#include <Engine/World.h>
#include <UObject/ObjectPtr.h>
#include <UObject/UnrealType.h>

// --------------------------------------------------------------------------------------------------------------------

CK_DEFINE_HAS_CAST_CONV_HANDLE_TYPESAFE(UCk_Utils_EntityScript_UE, FCk_Handle_EntityScript, ck::FFragment_EntityScript);

// --------------------------------------------------------------------------------------------------------------------

namespace ck_entity_script_utils
{
    // While a CkSnapshot load is REBUILDING the world, the loader is the SOLE creator of world population: saved
    // rows respawn through its own window (FCk_ScopedLoaderSpawnWindow) and replayed constructions re-create their
    // ConstructSpawned children. During DEMOLITION, no new population is admitted at all. Any other spawn is world
    // POLICY reacting to
    // the half-rebuilt world — a population census reading near-zero, an adopt-or-spawn task whose adopt scan
    // ran before the loader materialized the restored copy. Admitting those double-populates the world and
    // the next capture saves both copies (the save-inflation incident, 2026-07-29: +77 NPCs and a doubled
    // StoreDriver subordinate family in one save->load->save cycle). Suppressed spawns return an INVALID
    // pending handle; Promise_OnConstructed no-ops on it and the completion delegate reports
    // Failed_NotEnqueued — reconcile-shaped callers converge on their next real-world evaluation.
    //
    // The window stops at the rebuild, deliberately: once payloads start applying, a restored feature's own
    // composition legitimately spawns (a payload's deferred request, a construction the apply drives), and
    // refusing those breaks the restore itself. A PRODUCER that must not seed for the whole load asks
    // UCk_Utils_Snapshot_UE::Get_IsRebuildInProgress, which is true in every phase.
    auto Get_IsSpawnSuppressedByLoadGate(const FCk_Handle& InLifetimeOwner, const UObject* InEntityScriptClassOrArchetype) -> bool
    {
        const auto World = UCk_Utils_EntityLifetime_UE::Get_WorldForEntity(InLifetimeOwner);
        if (ck::Is_NOT_Valid(World))
        { return false; }

        const auto* EcsWorld = World->GetSubsystem<UCk_EcsWorld_Subsystem_UE>();
        if (ck::Is_NOT_Valid(EcsWorld))
        { return false; }

        const auto Hold = EcsWorld->Get_LoadHold();
        if (Hold == ECk_EcsWorld_LoadHold::Teardown)
        {
            ck::ecs::Verbose(TEXT("Request_SpawnEntity of [{}] under [{}] suppressed because ECS world teardown has begun"),
                InEntityScriptClassOrArchetype, InLifetimeOwner);
            return true;
        }

        const auto LoaderOwnsPopulation = Hold == ECk_EcsWorld_LoadHold::Rebuilding
            || Hold == ECk_EcsWorld_LoadHold::Escalated;

        if (NOT LoaderOwnsPopulation)
        { return false; }

        if (EcsWorld->Get_IsInLoaderSpawnWindow())
        { return false; }

        if (EcsWorld->Get_IsInRendezvousSpawnWindow())
        { return false; }

        if (UCk_Utils_EntityLifetime_UE::Get_IsInsideConstructionWindow(InLifetimeOwner))
        { return false; }

        ck::ecs::Warning(TEXT("Request_SpawnEntity of [{}] under [{}] SUPPRESSED: a CkSnapshot load owns the world. "
            "This spawn is a world-policy decision made against the half-rebuilt world — the loader respawns what "
            "the save recorded; spawn-on-demand logic must re-evaluate once the world is coherent. If this spawn "
            "re-creates IDENTITY-BEARING content the loader adopts (a SaveKey / adopt-label rendezvous target), "
            "declare it: Request_SpawnEntity_LoadRendezvous, or FCk_ScopedRendezvousSpawnWindow in C++."),
            InEntityScriptClassOrArchetype, InLifetimeOwner);
        return true;
    }

    auto ValidateRetainedSpawnParams(const TCHAR* InOperation, const FInstancedStruct& InSpawnParams) -> bool
    {
        if (NOT InSpawnParams.IsValid())
        { return true; }

        const auto* ScriptStruct = InSpawnParams.GetScriptStruct();
        const auto HasScriptStruct = ScriptStruct != nullptr;
        CK_ENSURE_IF_NOT(HasScriptStruct,
            TEXT("{} rejected EntityScript spawn params without a reflected struct type"), InOperation)
        { return false; }

        const auto Safety = ck::Analyze_UntracedStructSafety(ScriptStruct);
        const auto IsSpawnParamsSafe = Safety.IsGcIndependent();
        CK_ENSURE_IF_NOT(IsSpawnParamsSafe,
            TEXT("{} rejected unsafe EntityScript spawn params [{}]; [{}]: {}"),
            InOperation,
            ScriptStruct->GetName(),
            Safety.FailurePath,
            Safety.FailureReason)
        { return false; }

        return true;
    }

    // The ordering group a script class's instances are ordered in (the empty tag is the world's default group), or
    // unset for an unordered class. A CustomGroup class that names no group is ordered in the default group.
    auto Get_OrderingGroup(const UCk_EntityScript_UE* InScriptDefaults) -> TOptional<FGameplayTag>
    {
        if (ck::Is_NOT_Valid(InScriptDefaults))
        { return {}; }

        switch (InScriptDefaults->Get_OrderingPolicy())
        {
            case ECk_EntityScript_OrderingPolicy::Unordered:
            {
                return {};
            }
            case ECk_EntityScript_OrderingPolicy::DefaultGroup:
            {
                return FGameplayTag::EmptyTag;
            }
            case ECk_EntityScript_OrderingPolicy::CustomGroup:
            {
                CK_ENSURE_IF_NOT(InScriptDefaults->Get_OrderingGroup().IsValid(),
                    TEXT("EntityScript [{}] is ordered in a custom group but names no _OrderingGroup; ordering it in the default group"),
                    InScriptDefaults->GetClass())
                { return FGameplayTag::EmptyTag; }

                return InScriptDefaults->Get_OrderingGroup();
            }
            default:
            {
                CK_INVALID_ENUM(InScriptDefaults->Get_OrderingPolicy());
                return {};
            }
        }
    }

    // ----------------------------------------------------------------------------------------------------------------

    // The params generator emits F<ClassName>_SpawnParams for C++ and AngelScript script classes alike, and AngelScript
    // registers a struct without its F when the next character is upper case. A Blueprint class has none, so it resolves
    // to its nearest code ancestor's struct, which is flattened across that ancestor's hierarchy. Looked up by path so
    // CkEcs need not link AngelscriptCode.
    auto Get_SpawnParamsStruct(const UClass* InScriptClass) -> const UScriptStruct*
    {
        for (auto* Class = InScriptClass;
             Class != nullptr && Class != UCk_EntityScript_UE::StaticClass();
             Class = Class->GetSuperClass())
        {
            if (Cast<UBlueprintGeneratedClass>(Class) != nullptr)
            { continue; }

            auto StructName = ck::Format_UE(TEXT("F{}_SpawnParams"), Class->GetName());
            if (FChar::IsUpper(StructName[1]))
            { StructName.RightChopInline(1); }

            const auto StructPath = ck::Format_UE(TEXT("/Script/Angelscript.{}"), StructName);
            if (const auto* Struct = FindObject<UScriptStruct>(nullptr, *StructPath);
                Struct != nullptr)
            { return Struct; }
        }

        return nullptr;
    }

    auto Get_HasAnyField(const UScriptStruct* InStruct) -> bool
    {
        return static_cast<bool>(TFieldIterator<FProperty>{InStruct, EFieldIteratorFlags::IncludeSuper});
    }

    auto Get_ShouldDeriveSpawnParams(
        const FCk_Handle& InLifetimeOwner,
        const UCk_EntityScript_UE* InArchetype,
        const FInstancedStruct& InSpawnParams) -> bool
    {
        if (InSpawnParams.IsValid())
        { return false; }

        if (InArchetype->Get_EffectiveReplication() != ECk_Replication::Replicates)
        { return false; }

        // The injector would write into the class default object every entity of a NotInstanced class shares.
        if (InArchetype->Get_InstancingPolicy() == ECk_EntityScript_InstancingPolicy::NotInstanced)
        { return false; }

        return NOT InLifetimeOwner.Has<ck::FTag_EditorOnlyEntity>();
    }

    struct FSpawnParamsTypeMismatch
    {
        FString _Member;
        FString _ScriptType;
        FString _ParamsType;
    };

    // The inverse of UCk_Utils_EntityScript_UE::TryInjectEntityScriptSpawnParams. A member the struct names that the
    // script lacks keeps the struct's default (code-authored classes may share a struct); one the script holds as
    // another type is returned, because the injector copies by name and would write a stale struct's layout over it.
    auto Make_SpawnParamsFromArchetype(
        const UCk_EntityScript_UE* InArchetype,
        const UScriptStruct* InParamsStruct,
        TOptional<FSpawnParamsTypeMismatch>& OutTypeMismatch) -> FInstancedStruct
    {
        auto Params = FInstancedStruct{};
        Params.InitializeAs(InParamsStruct);
        auto* ParamsMemory = Params.GetMutableMemory();

        for (TFieldIterator<FProperty> PropIt(InParamsStruct, EFieldIteratorFlags::IncludeSuper); PropIt; ++PropIt)
        {
            const auto* ParamsProp = *PropIt;

            const auto& PropertyName = UCk_Utils_Reflection_UE::Get_SanitizedUserDefinedPropertyName(ParamsProp);
            const auto* ScriptProp = UCk_Utils_Reflection_UE::Get_PropertyBySanitizedName(
                const_cast<UCk_EntityScript_UE*>(InArchetype), PropertyName);

            if (ck::Is_NOT_Valid(ScriptProp))
            { continue; }

            auto* ParamsPropAddr = ParamsProp->ContainerPtrToValuePtr<uint8>(ParamsMemory);
            const auto* ScriptPropAddr = ScriptProp->ContainerPtrToValuePtr<uint8>(InArchetype);

            if (const auto* ParamsWeakObjectProp = CastField<FWeakObjectProperty>(ParamsProp))
            {
                if (const auto* ScriptObjectProp = CastField<FObjectPropertyBase>(ScriptProp);
                    ScriptObjectProp != nullptr && ScriptObjectProp->PropertyClass->IsChildOf(ParamsWeakObjectProp->PropertyClass))
                {
                    ParamsWeakObjectProp->SetObjectPropertyValue(
                        ParamsPropAddr,
                        ScriptObjectProp->GetObjectPropertyValue(ScriptPropAddr));
                    continue;
                }
            }
            else if (ParamsProp->SameType(ScriptProp))
            {
                ParamsProp->CopyCompleteValue(ParamsPropAddr, ScriptPropAddr);
                continue;
            }

            OutTypeMismatch = FSpawnParamsTypeMismatch{PropertyName, ScriptProp->GetCPPType(), ParamsProp->GetCPPType()};
            return {};
        }

        return Params;
    }

    struct FNotNameStableReference
    {
        const UObject* _Object = nullptr;
    };

    auto Find_NotNameStableReference(const UScriptStruct* InStruct, const void* InStructMemory) -> TOptional<FNotNameStableReference>;

    auto Find_NotNameStableReference(const FProperty* InProperty, const void* InValue) -> TOptional<FNotNameStableReference>
    {
        // A soft reference travels as its path.
        if (CastField<FSoftObjectProperty>(InProperty) != nullptr)
        { return {}; }

        if (const auto* ObjectProperty = CastField<FObjectPropertyBase>(InProperty))
        {
            if (const auto* Object = ObjectProperty->GetObjectPropertyValue(InValue);
                Object != nullptr && NOT Object->IsSupportedForNetworking())
            { return FNotNameStableReference{Object}; }

            return {};
        }

        if (const auto* ArrayProperty = CastField<FArrayProperty>(InProperty))
        {
            auto Elements = FScriptArrayHelper{ArrayProperty, InValue};
            for (auto Index = int32{0}; Index < Elements.Num(); ++Index)
            {
                if (auto Found = Find_NotNameStableReference(ArrayProperty->Inner, Elements.GetRawPtr(Index));
                    Found.IsSet())
                { return Found; }
            }

            return {};
        }

        if (const auto* StructProperty = CastField<FStructProperty>(InProperty))
        { return Find_NotNameStableReference(StructProperty->Struct, InValue); }

        return {};
    }

    auto Find_NotNameStableReference(const UScriptStruct* InStruct, const void* InStructMemory) -> TOptional<FNotNameStableReference>
    {
        for (TFieldIterator<FProperty> PropIt(InStruct, EFieldIteratorFlags::IncludeSuper); PropIt; ++PropIt)
        {
            for (auto ArrayIndex = int32{0}; ArrayIndex < PropIt->ArrayDim; ++ArrayIndex)
            {
                if (auto Found = Find_NotNameStableReference(*PropIt, PropIt->ContainerPtrToValuePtr<void>(InStructMemory, ArrayIndex));
                    Found.IsSet())
                { return Found; }
            }
        }

        return {};
    }

    // ----------------------------------------------------------------------------------------------------------------

    // Only a networked authority has a client to lose a value to.
    auto Get_ShouldReportInWorldOf(const FCk_Handle& InLifetimeOwner) -> bool
    {
#if UE_BUILD_SHIPPING
        return false;
#else
        const auto World = UCk_Utils_EntityLifetime_UE::Get_WorldForEntity(InLifetimeOwner);
        if (ck::Is_NOT_Valid(World))
        { return false; }

        return World->IsNetMode(NM_ListenServer) || World->IsNetMode(NM_DedicatedServer);
#endif
    }

    auto Request_MarkReported(FCk_Handle& InLifetimeOwner, const FString& InReportKey) -> bool
    {
        auto Registry = InLifetimeOwner.Get_RegistryView();
        auto AlreadyReported = false;
        Registry.SetContext<ck::FCtx_EntityScript_ArchetypeSpawnParamsReports>()._Reported.Add(InReportKey, &AlreadyReported);
        return NOT AlreadyReported;
    }

    auto Get_ReportKey(const TCHAR* InReport, const UCk_EntityScript_UE* InArchetype, const FString& InMember) -> FString
    {
        return ck::Format_UE(TEXT("{}|{}|{}"), InReport, InArchetype->GetClass()->GetPathName(), InMember);
    }

    auto Request_ReportNothingSent(
        FCk_Handle& InLifetimeOwner,
        const UCk_EntityScript_UE* InArchetype,
        const FString& InReportKey,
        const FString& InWhy) -> void
    {
        if (NOT Get_ShouldReportInWorldOf(InLifetimeOwner))
        { return; }

        if (NOT Request_MarkReported(InLifetimeOwner, InReportKey))
        { return; }

        ck::ecs::Warning(TEXT("EntityScript [{}] placed by [{}]: {}; none of the archetype's values were sent"),
            InArchetype->GetClass()->GetName(), InArchetype->GetPathName(), InWhy);
    }

#if WITH_EDITOR
    auto Request_ReportNonCarriedInstanceEdits(
        FCk_Handle& InLifetimeOwner,
        const UCk_EntityScript_UE* InArchetype) -> void
    {
        if (NOT Get_ShouldReportInWorldOf(InLifetimeOwner))
        { return; }

        const auto NotYetReported = UCk_Utils_EntityScript_UE::Get_NonCarriedInstanceEdits(InArchetype).FilterByPredicate(
        [&](const FString& InMember) -> bool
        {
            return Request_MarkReported(InLifetimeOwner, Get_ReportKey(TEXT("InstanceEdit"), InArchetype, InMember));
        });

        if (NotYetReported.IsEmpty())
        { return; }

        ck::ecs::Warning(TEXT("{}"), UCk_Utils_EntityScript_UE::Get_NonCarriedInstanceEditsReport(InArchetype, NotYetReported));
    }

    auto Get_IsInstanceEditCandidate(const FProperty* InProperty) -> bool
    {
        const auto* OwnerClass = InProperty->GetOwnerClass();
        if (OwnerClass == nullptr ||
            OwnerClass == UCk_EntityScript_UE::StaticClass() ||
            NOT OwnerClass->IsChildOf(UCk_EntityScript_UE::StaticClass()))
        { return false; }

        if (InProperty->HasAnyPropertyFlags(CPF_Transient | CPF_DuplicateTransient | CPF_NonPIEDuplicateTransient))
        { return false; }

        if (CastField<FDelegateProperty>(InProperty) != nullptr || CastField<FMulticastDelegateProperty>(InProperty) != nullptr)
        { return false; }

        static const auto NotSpawnParamMetaData = FName{TEXT("CkNotSpawnParam")};
        return NOT InProperty->HasMetaData(NotSpawnParamMetaData);
    }
#endif

    auto Get_SpawnParamsFromArchetype(
        FCk_Handle& InLifetimeOwner,
        const UCk_EntityScript_UE* InArchetype) -> FInstancedStruct
    {
#if WITH_EDITOR
        Request_ReportNonCarriedInstanceEdits(InLifetimeOwner, InArchetype);
#endif

        const auto* ParamsStruct = Get_SpawnParamsStruct(InArchetype->GetClass());
        if (ParamsStruct == nullptr || NOT Get_HasAnyField(ParamsStruct))
        { return {}; }

        // ValidateRetainedSpawnParams would refuse the spawn outright; sending nothing keeps today's behaviour.
        if (const auto Safety = ck::Analyze_UntracedStructSafety(ParamsStruct);
            NOT Safety.IsGcIndependent())
        {
            Request_ReportNothingSent(InLifetimeOwner, InArchetype, Get_ReportKey(TEXT("Unretainable"), InArchetype, {}),
                ck::Format_UE(TEXT("spawn params [{}] cannot be retained ({}: {})"),
                    ParamsStruct->GetName(), Safety.FailurePath, Safety.FailureReason));
            return {};
        }

        auto TypeMismatch = TOptional<FSpawnParamsTypeMismatch>{};
        auto Params = Make_SpawnParamsFromArchetype(InArchetype, ParamsStruct, TypeMismatch);
        if (TypeMismatch.IsSet())
        {
            Request_ReportNothingSent(InLifetimeOwner, InArchetype, Get_ReportKey(TEXT("TypeMismatch"), InArchetype, TypeMismatch->_Member),
                ck::Format_UE(TEXT("member [{}] is [{}] on the script but [{}] in spawn params [{}] (stale generated params?)"),
                    TypeMismatch->_Member, TypeMismatch->_ScriptType, TypeMismatch->_ParamsType, ParamsStruct->GetName()));
            return {};
        }

        // All or nothing: a partial struct would overwrite a class default that works on the client today with null.
        for (TFieldIterator<FProperty> PropIt(ParamsStruct, EFieldIteratorFlags::IncludeSuper); PropIt; ++PropIt)
        {
            for (auto ArrayIndex = int32{0}; ArrayIndex < PropIt->ArrayDim; ++ArrayIndex)
            {
                const auto Found = Find_NotNameStableReference(*PropIt, PropIt->ContainerPtrToValuePtr<void>(Params.GetMemory(), ArrayIndex));
                if (NOT Found.IsSet())
                { continue; }

                const auto Member = UCk_Utils_Reflection_UE::Get_SanitizedUserDefinedPropertyName(*PropIt);
                Request_ReportNothingSent(InLifetimeOwner, InArchetype, Get_ReportKey(TEXT("NotNameStable"), InArchetype, Member),
                    ck::Format_UE(TEXT("member [{}] references [{}], which is not name-stable for networking"),
                        Member, Found->_Object->GetPathName()));
                return {};
            }
        }

        return Params;
    }
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_Utils_EntityScript_UE::
    Get_ScriptClass(
        const FCk_Handle_EntityScript& InHandle)
    -> TSubclassOf<UCk_EntityScript_UE>
{
    const auto& Current = InHandle.Get<ck::FFragment_EntityScript>();

    CK_ENSURE_IF_NOT(ck::IsValid(Current.Get_Script()), TEXT("The EntityScript [{}] for Handle [{}] is NOT valid"),
        Current.Get_Script(), InHandle)
    { return {}; }

    return InHandle.Get<ck::FFragment_EntityScript>().Get_Script()->GetClass();
}

auto
    UCk_Utils_EntityScript_UE::
    Request_SpawnEntity(
        FCk_Handle& InLifetimeOwner,
        TSubclassOf<UCk_EntityScript_UE> InEntityScriptClass,
        FInstancedStruct InSpawnParams,
        const FCk_Delegate_Request_OnCompleted& InDelegate)
    -> FCk_Handle_PendingEntityScript
{
    if (NOT ck_entity_script_utils::ValidateRetainedSpawnParams(TEXT("Request_SpawnEntity"), InSpawnParams))
    {
        InDelegate.ExecuteIfBound(InLifetimeOwner, ECk_Request_OperationResult::Failed_NotEnqueued);
        return {};
    }

    const auto EntityScriptClassIsValid = ck::IsValid(InEntityScriptClass);
    CK_ENSURE_IF_NOT(EntityScriptClassIsValid,
        TEXT("EntityScriptClass [{}] is INVALID. Unable to SpawnEntity using LifetimeOwner [{}]."),
        InEntityScriptClass, InLifetimeOwner)
    {
        InDelegate.ExecuteIfBound(InLifetimeOwner, ECk_Request_OperationResult::Failed_NotEnqueued);
        return {};
    }

    const auto LifetimeOwnerIsValid = ck::IsValid(InLifetimeOwner);
    CK_ENSURE_IF_NOT(LifetimeOwnerIsValid,
        TEXT("LifetimeOwner is INVALID. Unable to SpawnEntity using EntityScriptClass [{}]."),
        InEntityScriptClass)
    {
        InDelegate.ExecuteIfBound(InLifetimeOwner, ECk_Request_OperationResult::Failed_NotEnqueued);
        return {};
    }

    const auto DefaultObject = InEntityScriptClass->GetDefaultObject<UCk_EntityScript_UE>();

    if (ck::IsValid(DefaultObject))
    {
        const auto IsNotActorBound = NOT DefaultObject->Get_IsActorBound();
        CK_ENSURE_IF_NOT(IsNotActorBound,
            TEXT("EntityScript [{}] is actor-bound. Add a Ck Entity Bridge to its Actor and call Request_SpawnLinkedEntity on it"),
            InEntityScriptClass)
        {
            InDelegate.ExecuteIfBound(InLifetimeOwner, ECk_Request_OperationResult::Failed_NotEnqueued);
            return {};
        }
    }

    if (ck_entity_script_utils::Get_IsSpawnSuppressedByLoadGate(InLifetimeOwner, InEntityScriptClass))
    {
        InDelegate.ExecuteIfBound(InLifetimeOwner, ECk_Request_OperationResult::Failed_NotEnqueued);
        return {};
    }

    if (ck::IsValid(DefaultObject))
    {
        if (DefaultObject->Get_EffectiveReplication() == ECk_Replication::Replicates &&
            UCk_Utils_Net_UE::Get_EntityNetMode(InLifetimeOwner) == ECk_Net_NetModeType::Client)
        {
            const auto& PendingEntity = UCk_Utils_EntityLifetime_UE::Request_CreateEntity(InLifetimeOwner);
            auto& PendingFragment = InLifetimeOwner.AddOrGet<ck::FFragment_PendingReplication>();
            PendingFragment.Add(InEntityScriptClass.Get(), PendingEntity, InSpawnParams);

            // Completion is LOCAL-machine: on a client the authority owns this spawn and nothing is queued
            // here, so there is no local processing to report. Promise_OnConstructed on the returned pending
            // handle is what resolves when the replicated entity arrives.
            InDelegate.ExecuteIfBound(PendingEntity, ECk_Request_OperationResult::Failed_NotEnqueued);

            return FCk_Handle_PendingEntityScript{PendingEntity};
        }
    }
    else
    {
        CK_ENSURE(ck::IsValid(DefaultObject),
            TEXT("The EntityScriptClass [{}] does NOT have a ClassDefaultObject (or could not load it). This "
                "may result in Replicated EntityScripts to have an additional copy on the clients!"), InEntityScriptClass);
    }

    auto NewEntity = UCk_Utils_EntityLifetime_UE::Request_CreateEntity(InLifetimeOwner);

    CK_CALLSTACK_RECORD_MSG(ck::FFragment_EntityScript, NewEntity,
        TEXT("Request_SpawnEntity called with class: {}"), InEntityScriptClass);

    const auto CDO = UCk_Utils_Object_UE::Get_ClassDefaultObject<UCk_EntityScript_UE>(InEntityScriptClass);
    return Add(NewEntity, MakeWeakObjectPtr(CDO), InSpawnParams, nullptr, InDelegate);
}

auto
    UCk_Utils_EntityScript_UE::
    Request_SpawnEntity_LoadRendezvous(
        FCk_Handle& InLifetimeOwner,
        TSubclassOf<UCk_EntityScript_UE> InEntityScriptClass,
        FInstancedStruct InSpawnParams,
        const FCk_Delegate_Request_OnCompleted& InDelegate)
    -> FCk_Handle_PendingEntityScript
{
    auto EcsWorld = static_cast<UCk_EcsWorld_Subsystem_UE*>(nullptr);
    if (const auto World = UCk_Utils_EntityLifetime_UE::Get_WorldForEntity(InLifetimeOwner);
        ck::IsValid(World))
    { EcsWorld = World->GetSubsystem<UCk_EcsWorld_Subsystem_UE>(); }

    const auto RendezvousWindow = FCk_ScopedRendezvousSpawnWindow{EcsWorld};
    return Request_SpawnEntity(InLifetimeOwner, InEntityScriptClass, InSpawnParams, InDelegate);
}

auto
    UCk_Utils_EntityScript_UE::
    Request_SpawnEntity_Archetype(
        FCk_Handle& InLifetimeOwner,
        UCk_EntityScript_UE* InEntityScriptClassArchetype,
        FInstancedStruct InSpawnParams,
        const FCk_Delegate_Request_OnCompleted& InDelegate)
    -> FCk_Handle_PendingEntityScript
{
    if (NOT ck_entity_script_utils::ValidateRetainedSpawnParams(TEXT("Request_SpawnEntity_Archetype"), InSpawnParams))
    {
        InDelegate.ExecuteIfBound(InLifetimeOwner, ECk_Request_OperationResult::Failed_NotEnqueued);
        return {};
    }

    const auto ArchetypeIsValid = ck::IsValid(InEntityScriptClassArchetype);
    CK_ENSURE_IF_NOT(ArchetypeIsValid,
        TEXT("EntityScriptClass [{}] is INVALID. Unable to SpawnEntity using LifetimeOwner [{}]."),
        InEntityScriptClassArchetype, InLifetimeOwner)
    {
        InDelegate.ExecuteIfBound(InLifetimeOwner, ECk_Request_OperationResult::Failed_NotEnqueued);
        return {};
    }

    const auto LifetimeOwnerIsValid = ck::IsValid(InLifetimeOwner);
    CK_ENSURE_IF_NOT(LifetimeOwnerIsValid,
        TEXT("LifetimeOwner is INVALID. Unable to SpawnEntity using EntityScriptClass [{}]."),
        InEntityScriptClassArchetype)
    {
        InDelegate.ExecuteIfBound(InLifetimeOwner, ECk_Request_OperationResult::Failed_NotEnqueued);
        return {};
    }

    const auto IsNotActorBound = NOT InEntityScriptClassArchetype->Get_IsActorBound();
    CK_ENSURE_IF_NOT(IsNotActorBound,
        TEXT("EntityScript [{}] is actor-bound. Add a Ck Entity Bridge to its Actor and call Request_SpawnLinkedEntity on it"),
        InEntityScriptClassArchetype)
    {
        InDelegate.ExecuteIfBound(InLifetimeOwner, ECk_Request_OperationResult::Failed_NotEnqueued);
        return {};
    }

    if (ck_entity_script_utils::Get_IsSpawnSuppressedByLoadGate(InLifetimeOwner, InEntityScriptClassArchetype))
    {
        InDelegate.ExecuteIfBound(InLifetimeOwner, ECk_Request_OperationResult::Failed_NotEnqueued);
        return {};
    }

    if (InEntityScriptClassArchetype->Get_EffectiveReplication() == ECk_Replication::Replicates &&
        UCk_Utils_Net_UE::Get_EntityNetMode(InLifetimeOwner) == ECk_Net_NetModeType::Client)
    {
        const auto& PendingEntity = UCk_Utils_EntityLifetime_UE::Request_CreateEntity(InLifetimeOwner);
        auto& PendingFragment = InLifetimeOwner.AddOrGet<ck::FFragment_PendingReplication>();
        PendingFragment.Add(InEntityScriptClassArchetype->GetClass(), PendingEntity, InSpawnParams);

        // See Request_SpawnEntity: nothing is queued locally on a client, so there is no local outcome.
        InDelegate.ExecuteIfBound(PendingEntity, ECk_Request_OperationResult::Failed_NotEnqueued);

        return FCk_Handle_PendingEntityScript{PendingEntity};
    }

    // A client rebuilds a replicated script from its class default plus the spawn params, never from this archetype.
    if (ck_entity_script_utils::Get_ShouldDeriveSpawnParams(InLifetimeOwner, InEntityScriptClassArchetype, InSpawnParams))
    { InSpawnParams = ck_entity_script_utils::Get_SpawnParamsFromArchetype(InLifetimeOwner, InEntityScriptClassArchetype); }

    auto NewEntity = UCk_Utils_EntityLifetime_UE::Request_CreateEntity(InLifetimeOwner);

    CK_CALLSTACK_RECORD_MSG(ck::FFragment_EntityScript, NewEntity,
        TEXT("Request_SpawnEntity called with class: {}"), InEntityScriptClassArchetype);

    return Add(NewEntity, InEntityScriptClassArchetype, InSpawnParams, nullptr, InDelegate);
}

auto
    UCk_Utils_EntityScript_UE::
    TryGet_EntityScript(
        const FCk_Handle& InHandle)
    -> UCk_EntityScript_UE*
{
    if (ck::Is_NOT_Valid(InHandle) || NOT InHandle.Has<ck::FFragment_EntityScript>())
    { return nullptr; }

    if (InHandle.Has<ck::FTag_EntityScript_HasEndedPlay>())
    { return nullptr; }

    auto* Script = InHandle.Get<ck::FFragment_EntityScript>().Get_Script().Get();

    CK_ENSURE_IF_NOT(ck::IsValid(Script),
        TEXT("The EntityScript of Handle [{}] is gone although the entity has not ended play"), InHandle)
    { return nullptr; }

    CK_ENSURE_IF_NOT(Script->Get_InstancingPolicy() != ECk_EntityScript_InstancingPolicy::NotInstanced,
        TEXT("TryGet_EntityScript refuses [{}] for Handle [{}]: a NotInstanced script is the archetype shared by "
            "every entity of its class"), Script, InHandle)
    { return nullptr; }

    return Script;
}

auto
    UCk_Utils_EntityScript_UE::
    TryGet_Entity_EntityScript_InOwnershipChain(
        const FCk_Handle& InHandle)
    -> FCk_Handle
{
    return UCk_Utils_EntityLifetime_UE::Get_EntityInOwnershipChain_If(InHandle,
    [&](const FCk_Handle& Handle)
    {
        return Handle.Has<ck::FFragment_EntityScript>();
    });
}

auto
    UCk_Utils_EntityScript_UE::
    Add(
        FCk_Handle& InScriptEntity,
        const TSubclassOf<UCk_EntityScript_UE>& InEntityScriptClass,
        const FInstancedStruct& InSpawnParams,
        const FCk_EntityScript_PostConstruction_Func& InOptionalFunc,
        const FCk_Delegate_Request_OnCompleted& InDelegate)
    -> FCk_Handle_PendingEntityScript
{
    return Add(InScriptEntity, InEntityScriptClass.GetDefaultObject(), InSpawnParams, InOptionalFunc, InDelegate);
}

auto
    UCk_Utils_EntityScript_UE::
    Add(
        FCk_Handle& InScriptEntity,
        const TWeakObjectPtr<UCk_EntityScript_UE>& InEntityScriptClassArchetype,
        const FInstancedStruct& InSpawnParams,
        const FCk_EntityScript_PostConstruction_Func& InOptionalFunc,
        const FCk_Delegate_Request_OnCompleted& InDelegate)
    -> FCk_Handle_PendingEntityScript
{
    return DoAdd(InScriptEntity, InEntityScriptClassArchetype, InSpawnParams, InOptionalFunc, InDelegate, nullptr);
}

auto
    UCk_Utils_EntityScript_UE::
    Add_ForBridge(
        FCk_Handle& InScriptEntity,
        const TWeakObjectPtr<UCk_EntityScript_UE>& InEntityScriptClassArchetype,
        const FInstancedStruct& InSpawnParams,
        UCk_EntityBridge_ActorComponent_UE* InBridge,
        const FCk_EntityScript_PostConstruction_Func& InOptionalFunc)
    -> FCk_Handle_PendingEntityScript
{
    CK_ENSURE_IF_NOT(ck::IsValid(InBridge),
        TEXT("Add_ForBridge called for EntityScript [{}] with an invalid Ck Entity Bridge"), InEntityScriptClassArchetype)
    { return {}; }

    CK_ENSURE_IF_NOT(ck::IsValid(InScriptEntity) && InScriptEntity.Has<ck::FFragment_Net_Params>(),
        TEXT("Add_ForBridge called for EntityScript [{}] on Entity [{}], which must exist and already carry its NetParams"),
        InEntityScriptClassArchetype, InScriptEntity)
    { return {}; }

    return DoAdd(InScriptEntity, InEntityScriptClassArchetype, InSpawnParams, InOptionalFunc, {}, InBridge);
}

auto
    UCk_Utils_EntityScript_UE::
    DoAdd(
        FCk_Handle& InScriptEntity,
        const TWeakObjectPtr<UCk_EntityScript_UE>& InEntityScriptClassArchetype,
        const FInstancedStruct& InSpawnParams,
        const FCk_EntityScript_PostConstruction_Func& InOptionalFunc,
        const FCk_Delegate_Request_OnCompleted& InDelegate,
        UCk_EntityBridge_ActorComponent_UE* InBridge)
    -> FCk_Handle_PendingEntityScript
{
    if (NOT ck_entity_script_utils::ValidateRetainedSpawnParams(TEXT("Add EntityScript"), InSpawnParams))
    {
        InDelegate.ExecuteIfBound(InScriptEntity, ECk_Request_OperationResult::Failed_NotEnqueued);
        return {};
    }

    CK_ENSURE_IF_NOT(ck::IsValid(InScriptEntity),
        TEXT("Cannot Add EntityScript [{}] to an INVALID Entity. Aborting to avoid operating on a dead Registry handle."),
        InEntityScriptClassArchetype)
    { return {}; }

    CK_ENSURE_IF_NOT(ck::IsValid(InEntityScriptClassArchetype), TEXT("Invalid EntityScript supplied, cannot request to Spawn Entity"))
    { return {}; }

    CK_ENSURE_IF_NOT(NOT Has(InScriptEntity),
        TEXT("Entity [{}] ALREADY has an EntityScript"), InScriptEntity)
    { return {}; }

    CK_ENSURE_IF_NOT(InEntityScriptClassArchetype->Get_IsActorBound() == ck::IsValid(InBridge),
        TEXT("EntityScript [{}] cannot be added to Entity [{}] this way. An actor-bound EntityScript is added only by "
             "UCk_EntityBridge_ActorComponent_UE::Request_SpawnLinkedEntity, and a bridge adds only actor-bound ones"),
        InEntityScriptClassArchetype, InScriptEntity)
    {
        InDelegate.ExecuteIfBound(InScriptEntity, ECk_Request_OperationResult::Failed_NotEnqueued);
        return {};
    }

    UCk_Utils_Handle_UE::Set_DebugName(InScriptEntity, *ck::Format_UE(TEXT("{}"), InEntityScriptClassArchetype));

    // Derive Net_Params from the archetype's effective replication intent combined with the TransientEntity's
    // NetMode/NetRole. Covers the transient-owner case (Request_CreateEntity skips Net_Params inheritance) and
    // direct Add() callers. When the entity already inherited Net_Params from a non-transient owner, respect that.
    if (NOT InScriptEntity.Has<ck::FFragment_Net_Params>())
    {
        const auto TransientEntity = UCk_Utils_EntityLifetime_UE::Get_TransientEntity(InScriptEntity);
        const auto& Settings = TransientEntity.Get<ck::FFragment_Net_Params>().Get_ConnectionSettings();

        const auto Replication = InEntityScriptClassArchetype->Get_EffectiveReplication();
        auto NetRole = Settings.Get_NetRole();

        if (Replication == ECk_Replication::Replicates
            && Settings.Get_NetMode() == ECk_Net_NetModeType::Client)
        {
            NetRole = ECk_Net_EntityNetRole::Proxy;
        }

        UCk_Utils_Net_UE::Add(InScriptEntity, FCk_Net_ConnectionSettings{
            Replication, Settings.Get_NetMode(), NetRole});
    }

    CK_CALLSTACK_RECORD_MSG(ck::FFragment_EntityScript, InScriptEntity,
        TEXT("Add() creating request entity for class: {}"), InEntityScriptClassArchetype);

    auto RequestEntity = UCk_Utils_EntityLifetime_UE::Request_CreateEntity(InScriptEntity);

    const auto LifetimeOwner = UCk_Utils_EntityLifetime_UE::Get_LifetimeOwner(InScriptEntity);

    const auto Request = FCk_Request_EntityScript_SpawnEntity{
                             InScriptEntity,
                             LifetimeOwner,
                             InEntityScriptClassArchetype}
                        .Set_ContextOwner(LifetimeOwner)
                        .Set_SpawnParams(InSpawnParams)
                        .Set_PostConstruction_Func(InOptionalFunc)
                        .Set_Bridge(InBridge);

    if (InDelegate.IsBound())
    { Request.Set_CompletionDelegate(InDelegate); }

    // The class default decides, never the archetype: an editor preview passes an instance.
    const auto* ScriptDefaults = InEntityScriptClassArchetype->GetClass()->GetDefaultObject<UCk_EntityScript_UE>();

    if (const auto OrderingGroup = ck_entity_script_utils::Get_OrderingGroup(ScriptDefaults);
        OrderingGroup.IsSet())
    {
        auto Registry = InScriptEntity.Get_RegistryView();
        auto& NextSequence = Registry.SetContext<ck::FCtx_EntityScript_OrderingSequence>()._NextByGroup.FindOrAdd(*OrderingGroup, 0);
        const auto Ordering = ck::FFragment_EntityScript_OrderingSequence{*OrderingGroup, NextSequence};
        ++NextSequence;

        // The sequence rides the request; the spawn step publishes it to the script entity once the script object
        // exists, so a spawn that fails before then leaves no stale sequence for a retry on this entity to collide with.
        RequestEntity.Add<ck::FFragment_EntityScript_RequestSpawnEntity_InOrder>(Request, Ordering);
    }
    else
    {
        RequestEntity.Add<ck::FFragment_EntityScript_RequestSpawnEntity>(Request);
    }

    CK_CALLSTACK_RECORD_MSG(ck::FFragment_EntityScript, InScriptEntity,
        TEXT("Spawn request entity created, awaiting processing"));

    return FCk_Handle_PendingEntityScript{InScriptEntity};
}

auto
    UCk_Utils_EntityScript_UE::
    TryInjectEntityScriptSpawnParams(
        UCk_EntityScript_UE* InEntityScript,
        const FInstancedStruct& InSpawnParams)
    -> void
{
    if (ck::Is_NOT_Valid(InEntityScript) || ck::Is_NOT_Valid(InSpawnParams))
    { return; }

    if (const auto& SpawnParamsStruct = InSpawnParams.GetScriptStruct();
        ck::IsValid(SpawnParamsStruct))
    {
        QUICK_SCOPE_CYCLE_COUNTER(TryInjectEntityScriptSpawnParams)
        const auto& SpawnParamsData = InSpawnParams.GetMemory();

        for (TFieldIterator<FProperty> PropIt(SpawnParamsStruct, EFieldIteratorFlags::IncludeSuper); PropIt; ++PropIt)
        {
            const auto* SpawnParamsProp = *PropIt;

            const auto& PropertyName = UCk_Utils_Reflection_UE::Get_SanitizedUserDefinedPropertyName(SpawnParamsProp);
            const auto* EntityScriptProp = UCk_Utils_Reflection_UE::Get_PropertyBySanitizedName(InEntityScript, PropertyName);

            if (ck::Is_NOT_Valid(EntityScriptProp))
            {
                // BP must have all properties in struct; code-authored (C++/AS) classes may legitimately receive
                // a shared struct and ignore extra fields. CLASS_CompiledFromBlueprint cannot be used to tell
                // them apart — the AS engine fork sets that flag on AngelScript classes too.
                CK_ENSURE_IF_NOT(ck::Is_NOT_Valid(::Cast<UBlueprintGeneratedClass>(InEntityScript->GetClass()), ck::IsValid_Policy_NullptrOnly{}),
                    TEXT("Failed to find ExposedOnSpawn Property [{}] on BP Entity Script [{}]. Cannot inject this SpawnParam"),
                    PropertyName,
                    InEntityScript)
                {}
                continue;
            }

            auto* EntityScriptPropAddr = EntityScriptProp->ContainerPtrToValuePtr<uint8>(InEntityScript);
            const auto* SpawnParamsPropAddr = SpawnParamsProp->ContainerPtrToValuePtr<uint8>(SpawnParamsData);

            // A request may retain a weak UObject reference even when the constructed script owns the object
            // strongly. Resolve the weak identity only here, while writing into the GC-traced EntityScript
            // UObject — this avoids retaining a bare actor address in the EnTT request queue.
            if (const auto* SpawnWeakObjectProp = CastField<FWeakObjectProperty>(SpawnParamsProp))
            {
                if (const auto* ScriptObjectProp = CastField<FObjectPropertyBase>(EntityScriptProp))
                {
                    ScriptObjectProp->SetObjectPropertyValue(
                        EntityScriptPropAddr,
                        SpawnWeakObjectProp->GetObjectPropertyValue(SpawnParamsPropAddr));
                    continue;
                }
            }

#if ENABLE_MT_DETECTOR
            // ---- Delegate MRSW bypass ----
            // Delegates start with an FMRSWRecursiveAccessDetector; a raw memory copy through FInstancedStruct
            // can leave it in a stale "writer active" state, causing false-positive race ensures. Initialize the
            // destination for a clean detector, then memcpy only the data fields that live after it.
            if (CastField<FDelegateProperty>(SpawnParamsProp))
            {
                const auto PropertySize = SpawnParamsProp->GetSize();
                EntityScriptProp->InitializeValue(EntityScriptPropAddr);

                constexpr auto DetectorSize = sizeof(FMRSWRecursiveAccessDetector);
                const auto DataSize = PropertySize - DetectorSize;
                if (DataSize > 0)
                {
                    FMemory::Memcpy(
                        EntityScriptPropAddr + DetectorSize,
                        SpawnParamsPropAddr + DetectorSize,
                        DataSize);
                }
                continue;
            }
#endif

            EntityScriptProp->CopyCompleteValue(EntityScriptPropAddr, SpawnParamsPropAddr);
        }
    }
}

#if WITH_EDITOR
auto
    UCk_Utils_EntityScript_UE::
    Get_NonCarriedInstanceEdits(
        const UCk_EntityScript_UE* InArchetype)
    -> TArray<FString>
{
    if (ck::Is_NOT_Valid(InArchetype))
    { return {}; }

    if (InArchetype->Get_EffectiveReplication() != ECk_Replication::Replicates ||
        InArchetype->Get_InstancingPolicy() == ECk_EntityScript_InstancingPolicy::NotInstanced)
    { return {}; }

    const auto* ScriptClass = InArchetype->GetClass();
    const auto* ClassDefaults = ScriptClass->GetDefaultObject();

    auto CarriedMembers = TSet<FString>{};
    if (const auto* ParamsStruct = ck_entity_script_utils::Get_SpawnParamsStruct(ScriptClass);
        ParamsStruct != nullptr)
    {
        for (TFieldIterator<FProperty> PropIt(ParamsStruct, EFieldIteratorFlags::IncludeSuper); PropIt; ++PropIt)
        { CarriedMembers.Add(UCk_Utils_Reflection_UE::Get_SanitizedUserDefinedPropertyName(*PropIt)); }
    }

    // Each of the archetype and its class default owns its own instance of a default subobject, so those are compared
    // by contents rather than by address.
    constexpr auto CompareFlags = PPF_DeepCompareInstances;

    auto NonCarried = TArray<FString>{};
    for (TFieldIterator<FProperty> PropIt(ScriptClass, EFieldIteratorFlags::IncludeSuper); PropIt; ++PropIt)
    {
        const auto* Property = *PropIt;

        if (NOT ck_entity_script_utils::Get_IsInstanceEditCandidate(Property))
        { continue; }

        auto Member = UCk_Utils_Reflection_UE::Get_SanitizedUserDefinedPropertyName(Property);
        if (CarriedMembers.Contains(Member))
        { continue; }

        for (auto ArrayIndex = int32{0}; ArrayIndex < Property->ArrayDim; ++ArrayIndex)
        {
            if (NOT Property->Identical_InContainer(InArchetype, ClassDefaults, ArrayIndex, CompareFlags))
            {
                NonCarried.Add(MoveTemp(Member));
                break;
            }
        }
    }

    return NonCarried;
}

auto
    UCk_Utils_EntityScript_UE::
    Get_NonCarriedInstanceEditsReport(
        const UCk_EntityScript_UE* InArchetype,
        const TArray<FString>& InMemberNames)
    -> FString
{
    if (ck::Is_NOT_Valid(InArchetype))
    { return {}; }

    return ck::Format_UE(
        TEXT("EntityScript [{}] placed by [{}] has instance-edited member(s) [{}] that are not spawn params. A client "
             "rebuilds this script from class defaults plus spawn params, so these values exist on the host only. Mark "
             "each member ExposeOnSpawn or move the value to the class defaults."),
        InArchetype->GetClass()->GetName(), InArchetype->GetPathName(), FString::Join(InMemberNames, TEXT(", ")));
}
#endif

auto
    UCk_Utils_EntityScript_UE::
    Request_ReplicateEntityScript(
        FCk_Handle& InHandle,
        const FCk_Handle& InReplicatedOwner,
        UCk_EntityScript_UE* InEntityScript,
        const FInstancedStruct& InSpawnParams,
        const TOptional<FCk_Handle>& InContextOwnerOverride)
    -> void
{
    if (NOT ck_entity_script_utils::ValidateRetainedSpawnParams(TEXT("Request_ReplicateEntityScript"), InSpawnParams))
    { return; }

    CK_ENSURE_IF_NOT(ck::IsValid(InEntityScript),
        TEXT("Cannot replicate EntityScript for [{}]: the EntityScript instance is invalid"), InHandle)
    { return; }

    auto ReplicatedOwner = InReplicatedOwner;
    const auto IsSelfOwned = ReplicatedOwner == InHandle;

    if (NOT IsSelfOwned)
    {
        CK_ENSURE_IF_NOT(UCk_Utils_Net_UE::Get_Replication(ReplicatedOwner) == ECk_Replication::Replicates,
            TEXT("Cannot replicate EntityScript for [{}]: replicated owner [{}] does NOT replicate"),
            InHandle, ReplicatedOwner)
        { return; }
    }

    CK_ENSURE_IF_NOT(InHandle.Has<TObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep>>(),
        TEXT("Cannot replicate EntityScript for [{}]: entity has no ReplicationDriver"), InHandle)
    { return; }

    const auto& OwnerReplicationDriver = IsSelfOwned
        ? InHandle.Get<TObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep>>()
        : ReplicatedOwner.Get<TObjectPtr<UCk_Fragment_EntityReplicationDriver_Rep>>();

    CK_ENSURE_IF_NOT(ck::IsValid(OwnerReplicationDriver),
        TEXT("Cannot replicate EntityScript for [{}]: owner [{}] ReplicationDriver is invalid"),
        InHandle, ReplicatedOwner)
    { return; }

    if (ReplicatedOwner.Has<ck::FTag_EntityJustCreated>())
    {
        OwnerReplicationDriver->Set_ExpectedNumberOfDependentReplicationDrivers(
            OwnerReplicationDriver->Get_ExpectedNumberOfDependentReplicationDrivers() + 1);
    }

    UCk_Utils_EntityReplicationDriver_UE::Request_Replicate(
        InHandle, ReplicatedOwner, InEntityScript->GetClass(), InSpawnParams, InContextOwnerOverride);

    InHandle.Add<ck::FTag_EntityReplicationDriver_FireOnDependentReplicationComplete>();
}

// --------------------------------------------------------------------------------------------------------------------

auto
    UCk_Utils_PendingEntityScript_UE::
    Promise_OnConstructed(
        FCk_Handle_PendingEntityScript& InPendingEntityScript,
        const FCk_Delegate_EntityScript_Constructed& InDelegate)
    -> void
{
    // Request_SpawnEntity returns an INVALID pending handle when the spawn was suppressed (notably during a
    // CkSnapshot load's world reconstitution) or after it already ensured on a bad class/owner. Binding would
    // then AddOrGet the signal fragment on a TOMBSTONE handle and ensure; no-op is correct — nothing spawned.
    if (ck::Is_NOT_Valid(InPendingEntityScript.Get_EntityUnderConstruction()))
    { return; }

    ck::UUtils_Signal_OnConstructed_PostFireUnbind::Bind(
        InPendingEntityScript.Get_EntityUnderConstruction(), InDelegate, ECk_Signal_BindingPolicy::FireIfPayloadInFlight);
}

auto
    UCk_Utils_PendingEntityScript_UE::
    Get_PendingHandle_ForConstructed(
        const FCk_Handle_EntityScript& InConstructed)
    -> FCk_Handle_PendingEntityScript
{
    CK_ENSURE_IF_NOT(ck::IsValid(InConstructed), TEXT("Get_PendingHandle_ForConstructed needs a valid constructed entity"))
    { return {}; }

    if (InConstructed.Has<ck::FFragment_EntityScript_MatchedPendingEntity>())
    { return FCk_Handle_PendingEntityScript{InConstructed.Get<ck::FFragment_EntityScript_MatchedPendingEntity>().Get_PendingEntity()}; }

    return FCk_Handle_PendingEntityScript{InConstructed};
}

auto
    UCk_Utils_PendingEntityScript_UE::
    Get_IsValid(
        const FCk_Handle_PendingEntityScript& InHandle)
    -> bool
{
    return ck::IsValid(InHandle);
}

auto
    UCk_Utils_PendingEntityScript_UE::
    Request_DestroyEntity(
        FCk_Handle_PendingEntityScript& InHandle,
        ECk_EntityLifetime_DestructionBehavior InDestructionBehavior)
    -> void
{
    auto EntityUnderConstruction = InHandle.Get_EntityUnderConstruction();
    UCk_Utils_EntityLifetime_UE::Request_DestroyEntity(EntityUnderConstruction, InDestructionBehavior);
}

// --------------------------------------------------------------------------------------------------------------------
