#include "CkEcs/EntityLifetime/CkEntityLifetime_Fragment.h"
#include "CkEcs/EntityLifetime/CkEntityLifetime_Utils.h"
#include "CkEcs/World/CkEcsWorld.h"

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING && !CK_DISABLE_ENSURE_CHECKS

// --------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Lifetime_LongOwnershipChain,
    "Ck.CkEcs.Lifetime.LongOwnershipChain",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

auto
    FCkTest_Lifetime_LongOwnershipChain::
    RunTest(const FString&)
    -> bool
{
    using Lifetime = UCk_Utils_EntityLifetime_UE;
    auto World = ck::FEcsWorld{};
    const auto Root = Lifetime::Get_TransientEntity(World.Get_Registry());
    auto Parent = Lifetime::Request_CreateEntity(Root, {});
    auto Leaf = Parent;
    constexpr auto Depth = 24;
    for (auto Index = 1; Index < Depth; ++Index)
    {
        if (NOT TestTrue(TEXT("Owner admitted"), ck::IsValid(Leaf)))
        { return false; }
        Leaf = Lifetime::Request_CreateEntity(Leaf, {});
    }

    auto Calls = 0;
    const auto FindRoot = [&](const FCk_Handle& InEntity)
    {
        ++Calls;
        return InEntity == Root;
    };
    const auto Found = Lifetime::Get_EntityInOwnershipChain_If(Leaf, FindRoot);
    TestTrue(TEXT("Traversal reaches the root beyond inline storage"), Found == Root);
    TestEqual(TEXT("Each link is visited once"), Calls, Depth + 1);

    // Simulate a malformed imported graph with the back edge beyond the first eight owners.
    AddExpectedError(TEXT("Lifetime ownership would contain an invalid entity or cycle"),
        EAutomationExpectedErrorFlags::Contains, 0);
    Parent.Replace<ck::FFragment_LifetimeOwner>(Leaf);
    Calls = 0;
    const auto Rejected = Lifetime::Get_EntityInOwnershipChain_If(Leaf, FindRoot);
    TestTrue(TEXT("Cycle is rejected before invoking the predicate"),
        ck::Is_NOT_Valid(Rejected) && Calls == 0);
    TestTrue(TEXT("Validation does not repair a malformed edge"), Lifetime::Get_LifetimeOwner(Parent) == Leaf);
    Parent.Replace<ck::FFragment_LifetimeOwner>(Root);
    return true;
}

#endif
