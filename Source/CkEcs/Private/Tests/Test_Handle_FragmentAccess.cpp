#include "CkEcs/Handle/CkHandle.h"
#include "CkEcs/World/CkEcsWorld.h"

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

#include "CkCore/Ensure/CkEnsure_Tracker.h"

namespace ck_handle_access_test
{
    struct FValue
    {
        inline static int32 Defaults = 0;

        FValue() { ++Defaults; }
        explicit FValue(int32 InValue) : _Value{InValue} {}

        int32 _Value = 0;
    };

    struct FTag {};
}

// --------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Handle_FragmentAccess,
    "Ck.CkEcs.Handle.FragmentAccess",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

auto
    FCkTest_Handle_FragmentAccess::
    RunTest(const FString&)
    -> bool
{
    using namespace ck_handle_access_test;

    auto World = ck::FEcsWorld{};
    auto* Registry = ck::registry_table::TryResolve(World.Get_Registry().Get_RegistryHandle());
    if (NOT TestNotNull(TEXT("Registry is live"), Registry))
    { return false; }

    const auto* ReadOnly = Registry;
    const auto Id = Registry->create();
    auto Handle = ck::MakeHandle(FCk_Entity{Id}, World.Get_Registry());
    const auto& View = Handle;
    TestTrue(TEXT("Queries do not create missing pools"),
        NOT View.Has<FValue>() && NOT View.Has_Any<FValue, FTag>() && NOT View.Has_All<FValue, FTag>() &&
        ReadOnly->storage<FValue>() == nullptr && ReadOnly->storage<FTag>() == nullptr);

    auto& Stored = Registry->emplace<FValue>(Id, 17);
    TestTrue(TEXT("One of two components"), View.Has<FValue>() &&
        View.Has_Any<FTag, FValue>() && NOT View.Has_All<FValue, FTag>());
    Registry->emplace<FTag>(Id);
    TestTrue(TEXT("A tag participates without a payload"), View.Has_All<FTag, FValue>() &&
        &View.Get<FTag>() == &View.Get<FTag>() && &Handle.Get<FTag>() == &Handle.Get<FTag>());

    const auto PreviousDefaults = FValue::Defaults;
    TestTrue(TEXT("Mutable and const references alias the stored component"),
        &Handle.Get<FValue>() == &Stored && &View.Get<FValue>() == &Stored);
    Handle.Get<FValue>()._Value = 31;
    TestEqual(TEXT("Write through the handle"), View.Get<FValue>()._Value, 31);
    TestEqual(TEXT("Both handle and registry initialize each overload's nontrivial fallback once"),
        FValue::Defaults, PreviousDefaults == 0 ? 4 : PreviousDefaults);

#if !CK_DISABLE_ENSURE_CHECKS
    // Exercise the registry itself. Failed handle checks return before the raw accessors run.
    {
        auto Present = World.Get_Registry();
        const auto& ConstPresent = Present;
        const auto ValidId = FCk_Entity{Id};
        const auto CheckRejected = [&](FCk_Registry InView, FCk_Entity InEntity, const FValue* InLiveValue)
        {
#if !CK_DISABLE_ENSURE_DEBUGGING
            // One CK occurrence can reach both the output log and the editor message log.
            const auto& Tracker = ck::ensure::Get_EnsureOccurrenceTracker();
            const auto Before = Tracker.GetTotalCount();
#endif
            const auto& ConstView = InView;
            TestTrue(TEXT("Mutable tag rejected"), &InView.Get<FTag>(InEntity) != &Present.Get<FTag>(ValidId));
            TestTrue(TEXT("Const tag rejected"), &ConstView.Get<FTag>(InEntity) != &ConstPresent.Get<FTag>(ValidId));
            TestTrue(TEXT("Mutable value rejected"), &InView.Get<FValue>(InEntity) != InLiveValue);
            TestTrue(TEXT("Const value rejected"), &ConstView.Get<FValue>(InEntity) != InLiveValue);
#if !CK_DISABLE_ENSURE_DEBUGGING
            TestEqual(TEXT("Four rejected reads produce four diagnostics"), Tracker.GetTotalCount(), Before + 4);
#endif
        };

#if !CK_DISABLE_ENSURE_DEBUGGING
        AddExpectedError(TEXT("registry_table::Resolve called with an unset handle"), EAutomationExpectedErrorFlags::Contains, 0);
        AddExpectedError(TEXT("Stale FCk_RegistryHandle"), EAutomationExpectedErrorFlags::Contains, 0);
        AddExpectedError(TEXT("Unable to Get Fragment. Fragment"), EAutomationExpectedErrorFlags::Contains, 0);
#endif
        CheckRejected(FCk_Registry{}, ValidId, &Stored);
        auto Stale = FCk_Registry{};
        auto OldId = FCk_Entity{};
        {
            auto Transient = ck::FEcsWorld{};
            Stale = Transient.Get_Registry();
            auto* Other = ck::registry_table::TryResolve(Stale.Get_RegistryHandle());
            if (NOT TestNotNull(TEXT("Temporary registry is live"), Other))
            { return false; }
            OldId = FCk_Entity{Other->create()};
            CheckRejected(Stale, OldId, &Stored);
            const auto* ConstOther = Other;
            TestTrue(TEXT("Rejected reads create no pools"),
                ConstOther->storage<FValue>() == nullptr && ConstOther->storage<FTag>() == nullptr);
        }

        auto Replacement = ck::FEcsWorld{};
        const auto NewSlot = Replacement.Get_Registry().Get_RegistryHandle();
        auto* NextRegistry = ck::registry_table::TryResolve(NewSlot);
        if (NOT TestNotNull(TEXT("Replacement registry is live"), NextRegistry))
        { return false; }
        const auto NewId = NextRegistry->create();
        TestTrue(TEXT("The slot and entity index were reused with a different registry generation"),
            NewSlot.SlotIndex == Stale.Get_RegistryHandle().SlotIndex &&
            NewSlot.Generation != Stale.Get_RegistryHandle().Generation && NewId == OldId.Get_ID());
        NextRegistry->emplace<FTag>(NewId);
        const auto& NewValue = NextRegistry->emplace<FValue>(NewId, 83);
        CheckRejected(Stale, OldId, &NewValue);
        TestTrue(TEXT("Stale reads cannot access the replacement payload"),
            NextRegistry->get<FValue>(NewId)._Value == 83 && Stored._Value == 31);
    }
#endif

    Registry->emplace<ck::FTag_DestroyEntity_Teardown>(Id);
    TestTrue(TEXT("Readers still see the payload during teardown"),
        ck::Is_NOT_Valid(Handle) && View.Has<FValue>() && &View.Get<FValue>() == &Stored &&
        &Handle.Get<FValue, ck::IsValid_Policy_IncludePendingKill>() == &Stored);

#if !CK_DISABLE_ENSURE_CHECKS
    AddExpectedError(TEXT("about to be DESTROYED"), EAutomationExpectedErrorFlags::Contains, 0);
    TestTrue(TEXT("Default writes and explicit strict reads reject teardown"),
        &Handle.Get<FValue>() != &Stored && &View.Get<FValue, ck::IsValid_Policy_Default>() != &Stored);
#endif

    Registry->remove<ck::FTag_DestroyEntity_Teardown>(Id);
    Registry->remove<FValue>(Id);
    TestTrue(TEXT("Removal leaves only the tag"), NOT View.Has<FValue>() &&
        View.Has_Any<FValue, FTag>() && NOT View.Has_All<FValue, FTag>());
#if !CK_DISABLE_ENSURE_CHECKS
    AddExpectedError(TEXT("is missing Fragment"), EAutomationExpectedErrorFlags::Contains, 0);
    const auto* Missing = &View.Get<FValue>();
    TestFalse(TEXT("Failed access does not insert a value"), View.Has<FValue>());
    auto& Readded = Registry->emplace<FValue>(Id, 47);
    TestTrue(TEXT("Re-adding sees the new value"), &View.Get<FValue>() != Missing &&
        &View.Get<FValue>() == &Readded && View.Get<FValue>()._Value == 47);
#endif

    Registry->destroy(Id);
    const auto Next = Registry->create();
    Registry->emplace<FValue>(Next, 59);
    const auto Live = ck::MakeHandle(FCk_Entity{Next}, World.Get_Registry());
    TestTrue(TEXT("A recycled index does not revive a stale entity"),
        NOT View.Has_Any<FValue, FTag>() && Live.Has<FValue>() && Live.Get<FValue>()._Value == 59);
#if !CK_DISABLE_ENSURE_CHECKS
    auto Expired = FCk_Handle{};
    {
        auto ShortLived = ck::FEcsWorld{};
        auto* Other = ck::registry_table::TryResolve(ShortLived.Get_Registry().Get_RegistryHandle());
        if (NOT TestNotNull(TEXT("Short-lived registry is live"), Other))
        { return false; }
        Expired = ck::MakeHandle(FCk_Entity{Other->create()}, ShortLived.Get_Registry());
    }
    AddExpectedError(TEXT("does NOT have a valid Registry"), EAutomationExpectedErrorFlags::Contains, 0);
    TestTrue(TEXT("Every query rejects an expired registry"),
        NOT Expired.Has<FTag>() && NOT Expired.Has_Any<FTag, FValue>() && NOT Expired.Has_All<FTag, FValue>());
#endif
    return true;
}

#endif
