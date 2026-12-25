#include "CkEcs/Handle/CkHandle.h"

#include "CkEcs/EntityLifetime/CkEntityLifetime_Utils.h"
#include "CkEcs/World/CkEcsWorld.h"

#include "Async/ParallelFor.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

// --------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Handle_Validity,
    "Ck.CkEcs.Handle.ValidityAcrossDestructionPhases",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

auto
    FCkTest_Handle_Validity::
    RunTest(const FString&)
    -> bool
{
    using EPhase = ECk_EntityLifetime_DestructionPhase;
    const auto MatchesLifetime = [](const FCk_Handle& InHandle)
    {
        const auto Expected = ck::IsValid(InHandle, ck::IsValid_Policy_IncludePendingKill{}) &&
            NOT UCk_Utils_EntityLifetime_UE::Get_IsPendingDestroy(InHandle, EPhase::Teardown) &&
            NOT UCk_Utils_EntityLifetime_UE::Get_IsPendingDestroy(InHandle, EPhase::Destroyed);
        return ck::IsValid(InHandle) == Expected;
    };

    TestTrue(TEXT("Unset handle is rejected without querying its tags"),
        MatchesLifetime(FCk_Handle{}) && ck::Is_NOT_Valid(FCk_Handle{}));

    auto World = ck::FEcsWorld{};
    const auto Slot = World.Get_Registry().Get_RegistryHandle();
    auto* Registry = ck::registry_table::TryResolve(Slot);
    if (NOT TestNotNull(TEXT("Registry is live"), Registry))
    { return false; }

    // Form even out-of-order phase combinations. No one destruction tag implies the others.
    constexpr auto NumCases = 32;
    TArray<FCk_Handle> Cases;
    Cases.Reserve(NumCases);
    for (auto Mask = 0; Mask < NumCases; ++Mask)
    {
        const auto Id = Registry->create();
        const auto Handle = ck::MakeHandle(FCk_Entity{Id}, World.Get_Registry());
        if (Mask == 0)
        {
            const auto* View = Registry;
            TestTrue(TEXT("Fresh handle is valid"), ck::IsValid(Handle));
            TestTrue(TEXT("Validity does not create missing pools"),
                View->storage<ck::FTag_DestroyEntity_Teardown>() == nullptr &&
                View->storage<ck::FTag_DestroyEntity_Await>() == nullptr &&
                View->storage<ck::FTag_DestroyEntity_Finalize>() == nullptr);
        }
        if (Mask & 1)  { Registry->emplace<ck::FTag_DestroyEntity_Initiate>(Id); }
        if (Mask & 2)  { Registry->emplace<ck::FTag_DestroyEntity_EndPlay>(Id); }
        if (Mask & 4)  { Registry->emplace<ck::FTag_DestroyEntity_Teardown>(Id); }
        if (Mask & 8)  { Registry->emplace<ck::FTag_DestroyEntity_Await>(Id); }
        if (Mask & 16) { Registry->emplace<ck::FTag_DestroyEntity_Finalize>(Id); }

        TestTrue(FString::Printf(TEXT("Phase mask %d matches the lifetime policy"), Mask),
            MatchesLifetime(Handle) && ck::IsValid(Handle) == (Mask < 4) &&
            ck::IsValid(Handle, ck::IsValid_Policy_IncludePendingKill{}));
        Cases.Add(Handle);
    }

    uint8 Matches[NumCases] = {};
    ck::registry_table::BeginParallelRegion(Slot);
    ParallelFor(NumCases, [&](int32 InIndex)
    { Matches[InIndex] = MatchesLifetime(Cases[InIndex]); });
    ck::registry_table::EndParallelRegion(Slot);
    for (const auto Match : Matches)
    { TestTrue(TEXT("Parallel readers observe the same policy"), Match != 0); }

    const auto Id = Cases[4].Get_Entity().Get_ID();
    Registry->remove<ck::FTag_DestroyEntity_Teardown>(Id);
    TestTrue(TEXT("A removed tag no longer excludes the entity"), ck::IsValid(Cases[4]));
    Registry->destroy(Id);
    const auto Replacement = ck::MakeHandle(FCk_Entity{Registry->create()}, World.Get_Registry());
    TestTrue(TEXT("Recycling an entity leaves the old generation invalid"),
        ck::IsValid(Replacement) && ck::Is_NOT_Valid(Cases[4]) && MatchesLifetime(Cases[4]));

    FCk_Handle Expired;
    FCk_RegistryHandle OldSlot;
    {
        auto Other = ck::FEcsWorld{};
        OldSlot = Other.Get_Registry().Get_RegistryHandle();
        auto* OtherRegistry = ck::registry_table::TryResolve(OldSlot);
        if (NOT TestNotNull(TEXT("Second registry is live"), OtherRegistry))
        { return false; }
        const auto OtherId = OtherRegistry->create();
        Expired = ck::MakeHandle(FCk_Entity{OtherId}, Other.Get_Registry());
        OtherRegistry->emplace<ck::FTag_DestroyEntity_Finalize>(OtherId);
        TestTrue(TEXT("Lifetime tags are local to their registry"),
            OtherId == Cases[0].Get_Entity().Get_ID() && ck::Is_NOT_Valid(Expired) && ck::IsValid(Cases[0]));
        OtherRegistry->remove<ck::FTag_DestroyEntity_Finalize>(OtherId);
        TestTrue(TEXT("Handle is valid before world release"), ck::IsValid(Expired));
    }
    auto Reused = ck::FEcsWorld{};
    const auto ReusedSlot = Reused.Get_Registry().Get_RegistryHandle();
    auto* NewRegistry = ck::registry_table::TryResolve(ReusedSlot);
    if (NOT TestNotNull(TEXT("Replacement registry is live"), NewRegistry))
    { return false; }
    const auto Live = ck::MakeHandle(FCk_Entity{NewRegistry->create()}, Reused.Get_Registry());
    TestEqual(TEXT("World slot recycled"), ReusedSlot.SlotIndex, OldSlot.SlotIndex);
    TestTrue(TEXT("An expired registry handle stays invalid after reuse"),
        Live.Get_Entity() == Expired.Get_Entity() && ck::IsValid(Live) &&
        ck::Is_NOT_Valid(Expired) && MatchesLifetime(Expired));
    return true;
}

#endif
