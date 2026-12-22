#include "CkSnapshot/Snapshot/CkSnapshot_RelaySpread.h"

#include "Algo/Reverse.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

// --------------------------------------------------------------------------------------------------------------------

namespace ck_snapshot_relay_spread_spec
{
    using ck::snapshot::relay_spread::FChannelLoad;
    using ck::snapshot::relay_spread::FDependent;

    constexpr auto NoOwner = 0xFFFFFFFFu;

    auto Make_Row(uint32 InSavedId, uint32 InOwner, ECk_Snapshot_V3_Provenance InProvenance) -> FCk_Snapshot_V3_EntityEntry
    {
        return FCk_Snapshot_V3_EntityEntry{}
            .Set_SavedId(InSavedId)
            .Set_LifetimeOwnerSavedId(InOwner)
            .Set_Provenance(InProvenance);
    }

    auto Make_Dependents(int32 InCount, int32 InWeight) -> TArray<FDependent>
    {
        auto Dependents = TArray<FDependent>{};
        for (auto Index = 0; Index < InCount; ++Index)
        { Dependents.Add(FDependent{static_cast<uint32>(100 + Index), InWeight}); }
        return Dependents;
    }

    auto Get_Weight(const TArray<FDependent>& InDependents, uint32 InSavedId) -> int32
    {
        const auto* Found = InDependents.FindByPredicate([&](const FDependent& InDependent) { return InDependent._SavedId == InSavedId; });
        return Found != nullptr ? Found->_Weight : INDEX_NONE;
    }
}

// --------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Snapshot_RelaySpread_HostedRows,
    "Ck.CkSnapshot.RelaySpread.HostedRows",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCkTest_Snapshot_RelaySpread_HostedRows::RunTest(const FString&)
{
    using namespace ck_snapshot_relay_spread_spec;
    using EProvenance = ECk_Snapshot_V3_Provenance;

    const auto Entities = TArray<FCk_Snapshot_V3_EntityEntry>
    {
        Make_Row(1, NoOwner, EProvenance::EngineOwned),
        Make_Row(2, NoOwner, EProvenance::EngineOwned),
        // A plain dependent of the first channel with two rows below it
        Make_Row(10, 1, EProvenance::RuntimeSpawned),
        Make_Row(11, 10, EProvenance::ConstructSpawned),
        Make_Row(12, 11, EProvenance::RuntimeSpawned),
        // Built under the second channel although a row of the first dependent owns it
        Make_Row(13, 11, EProvenance::DefinitionBuilt).Set_ContextOwnerSavedId(2),
        // Built under the first dependent, its context owner
        Make_Row(14, NoOwner, EProvenance::DefinitionBuilt).Set_ContextOwnerSavedId(10),
        // Context owner not saved: the lifetime owner decides
        Make_Row(15, 2, EProvenance::DefinitionBuilt).Set_ContextOwnerSavedId(999),
        // Owns its Actor, so neither it nor what is below it replicates through the channel
        Make_Row(20, 2, EProvenance::RuntimeSpawned).Set_ActorClassPath(TEXT("/Script/Engine.Actor")),
        Make_Row(21, 20, EProvenance::RuntimeSpawned),
        // An Actor below a plain dependent
        Make_Row(30, 1, EProvenance::RuntimeSpawned),
        Make_Row(31, 30, EProvenance::RuntimeSpawned).Set_ActorClassPath(TEXT("/Script/Engine.Actor")),
        Make_Row(32, 31, EProvenance::RuntimeSpawned),
        // Re-created with the channel itself, and unrelated
        Make_Row(40, 1, EProvenance::ConstructSpawned),
        Make_Row(50, NoOwner, EProvenance::RuntimeSpawned),
        // Two rows that name each other
        Make_Row(60, 61, EProvenance::RuntimeSpawned),
        Make_Row(61, 60, EProvenance::RuntimeSpawned),
    };

    const auto Hosted = ck::snapshot::relay_spread::Get_HostedRows(Entities, TSet<uint32>{1, 2});

    TestEqual(TEXT("only rows the loader rebuilds under a channel are dependents"), Hosted._Dependents.Num(), 5);
    TestEqual(TEXT("a dependent weighs itself and everything below it"), Get_Weight(Hosted._Dependents, 10), 4);
    TestEqual(TEXT("a definition-built row is placed by its context owner"), Get_Weight(Hosted._Dependents, 13), 1);
    TestEqual(TEXT("an unsaved context owner falls back to the lifetime owner"), Get_Weight(Hosted._Dependents, 15), 1);
    TestEqual(TEXT("a dependent with its own Actor weighs nothing"), Get_Weight(Hosted._Dependents, 20), 0);
    TestEqual(TEXT("an Actor below a dependent takes its own subtree out"), Get_Weight(Hosted._Dependents, 30), 1);

    TestEqual(TEXT("a nested row leads to its dependent"), Hosted._DependentByRow.FindRef(12), 10u);
    TestEqual(TEXT("so does one built through its context owner"), Hosted._DependentByRow.FindRef(14), 10u);
    TestEqual(TEXT("so does one below an Actor"), Hosted._DependentByRow.FindRef(32), 30u);
    TestFalse(TEXT("a channel's own construction child has no dependent"), Hosted._DependentByRow.Contains(40));
    TestFalse(TEXT("an unrelated row has no dependent"), Hosted._DependentByRow.Contains(50));
    TestFalse(TEXT("an owner cycle has no dependent"), Hosted._DependentByRow.Contains(60));

    return true;
}

// --------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Snapshot_RelaySpread_Packing,
    "Ck.CkSnapshot.RelaySpread.Packing",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCkTest_Snapshot_RelaySpread_Packing::RunTest(const FString&)
{
    using namespace ck_snapshot_relay_spread_spec;
    using ck::snapshot::relay_spread::Get_Packing;

    {
        auto Channels = TArray<FChannelLoad>{};
        Channels.SetNum(3);
        const auto Packing = Get_Packing(Make_Dependents(12, 2), Channels, 0);
        TestEqual(TEXT("even split: every dependent is placed"), Packing.Num(), 12);
        for (const auto& Channel : Channels)
        {
            TestEqual(TEXT("even split: four dependents each"), Channel._Dependents, 4);
            TestEqual(TEXT("even split: equal weight each"), Channel._ReplicatedObjects, 8);
        }
    }
    {
        auto Channels = TArray<FChannelLoad>{FChannelLoad{10, 1}, FChannelLoad{0, 0}};
        auto Dependents = Make_Dependents(4, 1);
        Dependents.Add(FDependent{500, 9});
        Get_Packing(Dependents, Channels, 0);
        TestTrue(TEXT("what a channel already hosts counts, and the heaviest goes first"),
            FMath::Abs(Channels[0]._ReplicatedObjects - Channels[1]._ReplicatedObjects) <= 1);
    }
    {
        auto Channels = TArray<FChannelLoad>{};
        Channels.SetNum(4);
        Get_Packing(Make_Dependents(8, 0), Channels, 0);
        for (const auto& Channel : Channels)
        { TestEqual(TEXT("dependents that weigh nothing still spread"), Channel._Dependents, 2); }
    }
    {
        auto Channels = TArray<FChannelLoad>{FChannelLoad{0, 2}, FChannelLoad{100, 0}};
        const auto Packing = Get_Packing(Make_Dependents(3, 1), Channels, 3);
        TestEqual(TEXT("capacity: every dependent is placed"), Packing.Num(), 3);
        TestEqual(TEXT("capacity: the lighter channel stops at it"), Channels[0]._Dependents, 3);
        TestEqual(TEXT("capacity: the rest go to the channel with room"), Channels[1]._Dependents, 2);
    }
    {
        auto Channels = TArray<FChannelLoad>{FChannelLoad{5, 2}, FChannelLoad{1, 2}};
        const auto Packing = Get_Packing(Make_Dependents(2, 1), Channels, 2);
        TestEqual(TEXT("all full: every dependent is still placed"), Packing.Num(), 2);
        TestEqual(TEXT("all full: on the lightest channel"), Channels[1]._Dependents, 4);
    }
    {
        auto Dependents = Make_Dependents(20, 1);
        for (auto Index = 0; Index < Dependents.Num(); ++Index)
        { Dependents[Index]._Weight = Index % 5; }
        auto Reversed = Dependents;
        Algo::Reverse(Reversed);

        auto Channels = TArray<FChannelLoad>{};
        Channels.SetNum(3);
        auto ChannelsReversed = Channels;
        TestTrue(TEXT("the same dependents pack the same way in any order"),
            Get_Packing(Dependents, Channels, 0).OrderIndependentCompareEqual(Get_Packing(Reversed, ChannelsReversed, 0)));
    }
    {
        auto Channels = TArray<FChannelLoad>{};
        TestTrue(TEXT("no channel: nothing to place on"), Get_Packing(Make_Dependents(2, 1), Channels, 0).IsEmpty());
    }

    return true;
}

// --------------------------------------------------------------------------------------------------------------------

#endif // WITH_DEV_AUTOMATION_TESTS
