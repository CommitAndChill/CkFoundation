#pragma once

#include "CkInventory/Inventory/CkInventory_Utils.h"
#include "CkInventory/Item/CkItem_Utils.h"
#include "CkEcs/Persistence/CkPersistenceHandlerRegistry.h"

namespace ck::inventory_net
{
    struct FWaiting
    {
        FGameplayTag InventoryName;
        // INDEX_NONE when the inventory itself is what is missing
        int32 EntryIndex = INDEX_NONE;
        int32 NumEntries = 0;
        const TCHAR* Reason = nullptr;
    };

    template <typename TEntry>
    struct TAdmission
    {
        struct FTarget
        {
            FCk_Handle_Inventory Inventory;
            TArray<TEntry> Entries;
        };

        TArray<FTarget> Targets;
        TArray<FWaiting> Waiting;
    };

    // Unset when the snapshot is malformed. Read-only: the apply and the stall description both classify through it.
    template <typename TEntry, typename TSnapshot, typename TShapePredicate, typename TEntryReady>
    auto TryAdmit(
        const FCk_Handle& InOwner,
        const TArray<TSnapshot>& InSnapshots,
        TShapePredicate InHasShape,
        TEntryReady InEntryReady) -> TOptional<TAdmission<TEntry>>
    {
        const auto Inventories = UCk_Utils_Inventory_UE::RecordOfInventories_Utils::Get_ValidEntries(InOwner);
        auto Names = TSet<FGameplayTag>{};
        auto ItemIdentities = TSet<FCk_Handle_Item>{};
        auto Admission = TAdmission<TEntry>{};

        const auto TryGet_WaitReason = [&](const FCk_Handle_Inventory& Target, const TEntry& Entry) -> const TCHAR*
        {
            const auto Item = Entry.Get_ItemHandle();
            if (ck::Is_NOT_Valid(Item))
            { return TEXT("item reference unresolved"); }
            if (NOT UCk_Utils_Item_UE::Has(Item))
            { return TEXT("item entity is not an Item yet"); }
            if (NOT InEntryReady(Target, Entry))
            { return TEXT("item or inventory has no grid"); }
            return nullptr;
        };

        for (const auto& Snapshot : InSnapshots)
        {
            CK_ENSURE_IF_NOT(Snapshot.InventoryName.IsValid() && NOT Names.Contains(Snapshot.InventoryName),
                TEXT("Inventory named snapshot has an invalid or repeated inventory name [{}]"), Snapshot.InventoryName)
            { return {}; }
            Names.Add(Snapshot.InventoryName);
            auto Target = FCk_Handle_Inventory{};
            auto MatchingTargets = int32{0};
            for (const auto& Inventory : Inventories)
            {
                if (Inventory.Get<FFragment_Inventory_Params>().Get_Name() != Snapshot.InventoryName)
                { continue; }
                ++MatchingTargets;
                Target = Inventory;
            }
            if (MatchingTargets == 0)
            {
                Admission.Waiting.Add(FWaiting{Snapshot.InventoryName, INDEX_NONE, Snapshot.Items.Num(),
                    TEXT("inventory not composed on this client")});
                continue;
            }
            CK_ENSURE_IF_NOT(MatchingTargets == 1 && InHasShape(Target),
                TEXT("Inventory named snapshot target [{}] is ambiguous or has the wrong shape"), Snapshot.InventoryName)
            { return {}; }

            auto Resolved = TArray<TEntry>{};
            for (auto Index = int32{0}; Index < Snapshot.Items.Num(); ++Index)
            {
                const auto& Entry = Snapshot.Items[Index];
                if (const auto* Reason = TryGet_WaitReason(Target, Entry);
                    Reason != nullptr)
                {
                    Admission.Waiting.Add(FWaiting{Snapshot.InventoryName, Index, Snapshot.Items.Num(), Reason});
                    continue;
                }
                const auto Item = Entry.Get_ItemHandle();
                CK_ENSURE_IF_NOT(NOT ItemIdentities.Contains(Item),
                    TEXT("Inventory named snapshot repeats an item identity [{}] across its inventories"), Item)
                { return {}; }
                ItemIdentities.Add(Item);
                Resolved.Add(Entry);
            }
            Admission.Targets.Add({Target, MoveTemp(Resolved)});
        }
        return Admission;
    }

    // Applies what resolves and reports NotReady for the rest; only a malformed snapshot rejects the whole owner.
    template <typename TEntry, typename TSync, typename TSnapshot, typename TShapePredicate, typename TMakeEntry, typename TEntryReady>
    auto ApplyNamedSnapshots(
        FCk_Handle& InOwner,
        const TArray<TSnapshot>& InSnapshots,
        TShapePredicate InHasShape,
        TMakeEntry InMakeEntry,
        TEntryReady InEntryReady) -> ECk_Persistence_ApplyResult
    {
        struct FStagedInventory
        {
            FCk_Handle_Inventory Inventory;
            TArray<TEntry> Current;
            TArray<TEntry> Previous;
        };
        using FApplied = TFragment_Inventory_AppliedReplication<TEntry>;
        auto Staged = TArray<FStagedInventory>{};

        const auto Stage = [&](FCk_Handle_Inventory Inventory, const TArray<TEntry>& Current) -> bool
        {
            auto Previous = TArray<TEntry>{};
            if (Inventory.template Has<TSync>())
            {
                const auto& Sync = Inventory.template Get<TSync>();
                if (Sync.Get_ItemsToReplicate() == Current)
                { return true; }
                Previous = Sync.Get_ItemsToReplicate_Previous();
            }
            else if (Inventory.template Has<FApplied>())
            {
                Previous = Inventory.template Get<FApplied>().Items;
                if (Previous == Current)
                { return true; }
            }
            else
            {
                for (const auto& Item : UCk_Utils_Inventory_UE::RecordOfInventoryItems_Utils::Get_Entries(Inventory))
                {
                    CK_ENSURE_IF_NOT(ck::IsValid(Item),
                        TEXT("Inventory named snapshot found an invalid connected baseline item [{}]"), Item)
                    { return false; }
                    Previous.Add(InMakeEntry(Inventory, Item));
                }
            }
            Staged.Add(FStagedInventory{Inventory, Current, MoveTemp(Previous)});
            return true;
        };

        const auto Admission = TryAdmit<TEntry>(InOwner, InSnapshots, InHasShape, InEntryReady);
        if (NOT Admission.IsSet())
        { return ECk_Persistence_ApplyResult::Rejected; }

        for (const auto& Target : Admission->Targets)
        {
            if (NOT Stage(Target.Inventory, Target.Entries))
            { return ECk_Persistence_ApplyResult::Rejected; }
        }

        // A removed named inventory still composed locally must clear its old
        // membership. Unrelated local-only inventories have no applied baseline.
        for (const auto& Inventory : UCk_Utils_Inventory_UE::RecordOfInventories_Utils::Get_ValidEntries(InOwner))
        {
            const auto Name = Inventory.template Get<FFragment_Inventory_Params>().Get_Name();
            if (NOT InHasShape(Inventory)
                || InSnapshots.ContainsByPredicate([&](const TSnapshot& Snapshot) { return Snapshot.InventoryName == Name; }))
            { continue; }
            if (NOT Inventory.template Has<FApplied>() && NOT Inventory.template Has<TSync>())
            { continue; }
            if (NOT Stage(Inventory, {}))
            { return ECk_Persistence_ApplyResult::Rejected; }
        }

        for (auto& Pending : Staged)
        {
            // AddOrGet alone keeps an older queued value. Replace Current while
            // preserving the earliest unconsumed Previous captured above.
            auto& Sync = Pending.Inventory.template AddOrGet<TSync>(Pending.Current, Pending.Previous);
            Sync = TSync{MoveTemp(Pending.Current), MoveTemp(Pending.Previous)};
        }
        return Admission->Waiting.IsEmpty() ? ECk_Persistence_ApplyResult::Applied : ECk_Persistence_ApplyResult::NotReady;
    }

    // Empty when the snapshot waits on nothing.
    template <typename TEntry, typename TSnapshot, typename TShapePredicate, typename TEntryReady>
    auto DescribeWaiting(
        const FCk_Handle& InOwner,
        const TArray<TSnapshot>& InSnapshots,
        TShapePredicate InHasShape,
        TEntryReady InEntryReady) -> FString
    {
        const auto Admission = TryAdmit<TEntry>(InOwner, InSnapshots, InHasShape, InEntryReady);
        if (NOT Admission.IsSet() || Admission->Waiting.IsEmpty())
        { return {}; }

        const auto& First = Admission->Waiting[0];
        const auto FirstIsInventory = First.EntryIndex == INDEX_NONE;

        auto NumInventories = int32{0};
        for (const auto& Waiting : Admission->Waiting)
        { NumInventories += Waiting.EntryIndex == INDEX_NONE ? 1 : 0; }
        const auto NumEntries = Admission->Waiting.Num() - NumInventories;

        auto NumApplied = int32{0};
        for (const auto& Target : Admission->Targets)
        { NumApplied += Target.Entries.Num(); }

        const auto Subject = FirstIsInventory
            ? ck::Format_UE(TEXT("inventory [{}]"), First.InventoryName)
            : ck::Format_UE(TEXT("inventory [{}] entry index [{}] of [{}] entries"),
                First.InventoryName, First.EntryIndex, First.NumEntries);

        return ck::Format_UE(
            TEXT("{}: {} (also waiting: [{}] more entries, [{}] more inventories; applied [{}] entries in [{}] inventories)"),
            Subject, First.Reason, NumEntries - (FirstIsInventory ? 0 : 1), NumInventories - (FirstIsInventory ? 1 : 0),
            NumApplied, Admission->Targets.Num());
    }
}
