#pragma once

#include "CkUnrealComponent_Fragment_Data.h"

#include "CkCore/Macros/CkMacros.h"

#include "CkEcs/Signal/CkSignal_Macros.h"

#include "CkRecord/Record/CkRecord_Utils.h"

#include "Components/ActorComponent.h"
#include "Math/Transform.h"
#include "Misc/Optional.h"
#include "UObject/StrongObjectPtr.h"

// --------------------------------------------------------------------------------------------------------------------

class UCk_Utils_UnrealComponent_UE;

// --------------------------------------------------------------------------------------------------------------------

namespace ck
{
    // --------------------------------------------------------------------------------------------------------------------

    using FFragment_UnrealComponent_Params = FCk_UnrealComponent_Spec;

    // --------------------------------------------------------------------------------------------------------------------

    CK_DEFINE_ECS_TAG(FTag_UnrealComponent_NeedsSetup);
    CK_DEFINE_ECS_TAG(FTag_UnrealComponent_TickViaProcessor);
    CK_DEFINE_ECS_TAG(FTag_UnrealComponent_IsScene);

    // Roots the Spec's archetype until Setup instantiates from it: GC does not trace fragments, and a
    // load holds Setup for its whole rebuild while callers usually build the archetype on the spot.
    struct CKUNREALCOMPONENT_API FFragment_UnrealComponent_ArchetypePin
    {
    public:
        CK_GENERATED_BODY(FFragment_UnrealComponent_ArchetypePin);

    private:
        TStrongObjectPtr<UActorComponent> _Archetype;

    public:
        CK_DEFINE_CONSTRUCTORS(FFragment_UnrealComponent_ArchetypePin, _Archetype);
    };

    // Opt-out for FProcessor_UnrealComponent_PushTransform: the USceneComponent's world transform
    // is left to whoever owns it instead (typically Unreal physics after SetSimulatePhysics +
    // K2_DetachFromComponent, which the ECS push would otherwise overwrite).
    CK_DEFINE_ECS_TAG(FTag_UnrealComponent_TransformPushDisabled);

    // Set by Request_BakeIntoJoltStaticWorld: this component's geometry lives in the Jolt static
    // world and EndPlay must remove its bodies before destroying the component.
    CK_DEFINE_ECS_TAG(FTag_UnrealComponent_BakedIntoStaticWorld);

    struct CKUNREALCOMPONENT_API FFragment_UnrealComponent
    {
    public:
        CK_GENERATED_BODY(FFragment_UnrealComponent);

        friend class FProcessor_UnrealComponent_Setup;
        friend class FProcessor_UnrealComponent_PushTransform;
        friend class FProcessor_UnrealComponent_Tick;
        friend class FProcessor_UnrealComponent_EndPlay;
        friend class ::UCk_Utils_UnrealComponent_UE;

    private:
        // WEAK — lifetime owned by the CkCore ObjectPooling subsystem (DestroyOnRelease)
        TWeakObjectPtr<UActorComponent> _Component;
        FCk_Handle _OwningEntity;

    public:
        CK_PROPERTY_GET(_Component);
        CK_PROPERTY_GET(_OwningEntity);

        CK_DEFINE_CONSTRUCTORS(FFragment_UnrealComponent, _OwningEntity);
    };

    // --------------------------------------------------------------------------------------------------------------------

    struct CKUNREALCOMPONENT_API FFragment_UnrealComponent_Requests
    {
    public:
        CK_GENERATED_BODY(FFragment_UnrealComponent_Requests);

    public:
        friend class FProcessor_UnrealComponent_HandleRequests;
        friend class ::UCk_Utils_UnrealComponent_UE;

    public:
        using RequestType = std::variant<FCk_Request_UnrealComponent_SetCustomPrimitiveData>;
        using RequestList = TArray<RequestType>;

    private:
        RequestList _Requests;

    public:
        CK_PROPERTY_GET(_Requests);
    };

    // --------------------------------------------------------------------------------------------------------------------

    struct FFragment_RecordOfUnrealComponents
        : public TFragment_RecordOfEntities<FCk_Handle_UnrealComponent>
    {
        using TFragment_RecordOfEntities::TFragment_RecordOfEntities;

        friend class FProcessor_UnrealComponent_PushTransform;
        friend class FProcessor_UnrealComponent_PushTransform_BeforeCleanup;

    private:
        // Session-only projection cache. The inherited record serializer handles entries only.
        TOptional<FTransform> _LastProjectedOwnerTransform;
    };

    CK_DEFINE_RECORD_OF_ENTITIES_UTILS(RecordOfUnrealComponents_Utils, FFragment_RecordOfUnrealComponents);

    // --------------------------------------------------------------------------------------------------------------------

    CK_DEFINE_SIGNAL_AND_UTILS_WITH_DELEGATE(
        CKUNREALCOMPONENT_API,
        UnrealComponent_OnAdded,
        FCk_Delegate_UnrealComponent_OnAdded,
        FCk_Handle_UnrealComponent);

    CK_DEFINE_SIGNAL_AND_UTILS_WITH_DELEGATE(
        CKUNREALCOMPONENT_API,
        UnrealComponent_OnRemoved,
        FCk_Delegate_UnrealComponent_OnRemoved,
        FCk_Handle_UnrealComponent);
}

// --------------------------------------------------------------------------------------------------------------------
