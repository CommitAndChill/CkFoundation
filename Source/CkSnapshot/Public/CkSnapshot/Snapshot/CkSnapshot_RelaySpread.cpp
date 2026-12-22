#include "CkSnapshot/Snapshot/CkSnapshot_RelaySpread.h"

// --------------------------------------------------------------------------------------------------------------------

namespace ck::snapshot::relay_spread
{
    struct FRowHost
    {
        int32 _DependentIndex = INDEX_NONE;
        bool _ReplicatesThroughChannel = false;
    };

    auto
        Get_HostedRows(
            const TArray<FCk_Snapshot_V3_EntityEntry>& InEntities,
            const TSet<uint32>& InChannelRows)
        -> FHostedRows
    {
        auto Result = FHostedRows{};

        auto EntryIndexByRow = TMap<uint32, int32>{};
        EntryIndexByRow.Reserve(InEntities.Num());
        for (auto Index = 0; Index < InEntities.Num(); ++Index)
        { EntryIndexByRow.Add(InEntities[Index].Get_SavedId(), Index); }

        // The owner the loader builds the row under (DoRebuild_Tick): a definition-built row prefers its context owner.
        const auto Get_BuildOwner = [&](const FCk_Snapshot_V3_EntityEntry& InEntry) -> uint32
        {
            return InEntry.Get_Provenance() == ECk_Snapshot_V3_Provenance::DefinitionBuilt &&
                EntryIndexByRow.Contains(InEntry.Get_ContextOwnerSavedId())
                    ? InEntry.Get_ContextOwnerSavedId()
                    : InEntry.Get_LifetimeOwnerSavedId();
        };

        auto HostByRow = TMap<uint32, FRowHost>{};
        HostByRow.Reserve(InEntities.Num());

        for (const auto& Entry : InEntities)
        {
            const auto IsRebuiltByLoader = Entry.Get_Provenance() == ECk_Snapshot_V3_Provenance::RuntimeSpawned ||
                Entry.Get_Provenance() == ECk_Snapshot_V3_Provenance::DefinitionBuilt;

            if (NOT IsRebuiltByLoader || InChannelRows.Contains(Entry.Get_SavedId()))
            { continue; }

            if (NOT InChannelRows.Contains(Entry.Get_LifetimeOwnerSavedId()) && NOT InChannelRows.Contains(Get_BuildOwner(Entry)))
            { continue; }

            const auto OwnsItsActor = NOT Entry.Get_ActorClassPath().IsEmpty();
            HostByRow.Add(Entry.Get_SavedId(), FRowHost{Result._Dependents.Num(), NOT OwnsItsActor});
            Result._Dependents.Add(FDependent{Entry.Get_SavedId(), 0});
        }

        auto Path = TArray<int32>{};
        for (const auto& Entry : InEntities)
        {
            Path.Reset();

            auto Row = Entry.Get_SavedId();
            while (NOT HostByRow.Contains(Row))
            {
                // Entered before it is known, so a cycle of owners ends here with no host
                HostByRow.Add(Row, FRowHost{});

                const auto* EntryIndex = EntryIndexByRow.Find(Row);
                if (EntryIndex == nullptr || InChannelRows.Contains(Row))
                { break; }

                Path.Add(*EntryIndex);
                Row = Get_BuildOwner(InEntities[*EntryIndex]);
            }

            auto Host = HostByRow.FindChecked(Row);
            for (auto Index = Path.Num() - 1; Index >= 0; --Index)
            {
                const auto& Below = InEntities[Path[Index]];
                Host._ReplicatesThroughChannel = Host._ReplicatesThroughChannel && Below.Get_ActorClassPath().IsEmpty();
                HostByRow.Add(Below.Get_SavedId(), Host);
            }

            const auto& Own = HostByRow.FindChecked(Entry.Get_SavedId());
            if (Own._DependentIndex == INDEX_NONE)
            { continue; }

            auto& Dependent = Result._Dependents[Own._DependentIndex];
            Result._DependentByRow.Add(Entry.Get_SavedId(), Dependent._SavedId);
            if (Own._ReplicatesThroughChannel)
            { ++Dependent._Weight; }
        }

        return Result;
    }

    auto
        Get_Packing(
            TArray<FDependent> InDependents,
            TArray<FChannelLoad>& InOutChannels,
            int32 InMaxDependentsPerChannel)
        -> TMap<uint32, int32>
    {
        auto Packing = TMap<uint32, int32>{};

        if (InOutChannels.IsEmpty())
        { return Packing; }

        Packing.Reserve(InDependents.Num());

        InDependents.Sort([](const FDependent& InA, const FDependent& InB)
        { return InA._Weight != InB._Weight ? InA._Weight > InB._Weight : InA._SavedId < InB._SavedId; });

        const auto Get_IsFull = [InMaxDependentsPerChannel](const FChannelLoad& InChannel) -> bool
        { return InMaxDependentsPerChannel > 0 && InChannel._Dependents >= InMaxDependentsPerChannel; };

        for (const auto& Dependent : InDependents)
        {
            auto Best = 0;
            for (auto Index = 1; Index < InOutChannels.Num(); ++Index)
            {
                const auto& Candidate = InOutChannels[Index];
                const auto& Current = InOutChannels[Best];

                if (Get_IsFull(Candidate) != Get_IsFull(Current))
                {
                    if (Get_IsFull(Current))
                    { Best = Index; }
                    continue;
                }

                if (Candidate._ReplicatedObjects < Current._ReplicatedObjects ||
                    (Candidate._ReplicatedObjects == Current._ReplicatedObjects && Candidate._Dependents < Current._Dependents))
                { Best = Index; }
            }

            Packing.Add(Dependent._SavedId, Best);
            InOutChannels[Best]._ReplicatedObjects += Dependent._Weight;
            ++InOutChannels[Best]._Dependents;
        }

        return Packing;
    }
}

// --------------------------------------------------------------------------------------------------------------------
