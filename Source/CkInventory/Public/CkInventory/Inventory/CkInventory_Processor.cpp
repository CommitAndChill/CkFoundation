#include "CkInventory_Processor.h"

#include "CkCore/Algorithms/CkAlgorithms.h"
#include "CkCore/Payload/CkPayload.h"
#include "CkCore/Validation/CkIsValid.h"

#include "CkInventory/CkInventory_Log.h"
#include "CkInventory/Inventory/CkInventory_RequestHandlers.h"
#include "CkInventory/Inventory/CkInventory_Utils.h"
#include "CkInventory/Item/CkItem_Definition.h"
#include "CkInventory/Item/CkItem_Utils.h"
// Full defs for the churn's RunAfter (forward-declared in the header) — registration ordering needs them.
#include "CkInventory/Inventory/Spatial/CkInventory_Spatial_Processor.h"
#include "CkInventory/Inventory/DataOnly/CkInventory_DataOnly_Processor.h"

#include "CkEcs/ContextOwner/CkContextOwner_Utils.h"
#include "CkEcs/EntityLifetime/CkEntityLifetime_Utils.h"
#include "CkEcs/EntityScript/CkEntityScript.h"
#include "CkEcs/EntityScript/CkEntityScript_Fragment.h"
#include "CkEcs/Net/EntityReplicationDriver/CkEntityReplicationDriver_Utils.h"
#include "CkEcs/Scheduler/CkProcessorRegistration.h"

// --------------------------------------------------------------------------------------------------------------------

CK_REGISTER_PROCESSOR(ck::FProcessor_Inventory_FireSignals);
CK_REGISTER_PROCESSOR(ck::FProcessor_Inventory_MassTransfer_Churn);
CK_REGISTER_PROCESSOR(ck::FProcessor_Inventory_MassTransfer_CancelOnEndPlay);

// --------------------------------------------------------------------------------------------------------------------

namespace ck::inventory_processor
{
    auto
        Get_IsListedItemMissingReplicationDriver(
            const FCk_Handle_Inventory& InInventory,
            const FCk_Handle_Item& InItem)
        -> bool
    {
        if (UCk_Utils_EntityReplicationDriver_UE::Has(InItem) || InItem.Has<FTag_InventoryItem_MissingReplicationDriverReported>())
        { return false; }

        if (NOT UCk_Utils_EntityReplicationDriver_UE::Has(UCk_Utils_EntityLifetime_UE::Get_LifetimeOwner(InInventory)))
        { return false; }

        // Standalone has no client to miss the item, and an entity's own net mode reads Host there
        const auto* World = UCk_Utils_EntityLifetime_UE::Get_WorldForEntity(InInventory);
        return ck::IsValid(World) && (World->IsNetMode(NM_ListenServer) || World->IsNetMode(NM_DedicatedServer));
    }

    auto
        Report_ItemWithoutReplicationDriver(
            const FCk_Handle_Inventory& InInventory,
            FCk_Handle_Item InItem)
        -> void
    {
        CK_ENSURE_IF_NOT(NOT Get_IsListedItemMissingReplicationDriver(InInventory, InItem),
            TEXT("Replicated Inventory [{}] lists Item [{}] (context owner [{}]) that has no ReplicationDriver; "
                "clients can never resolve it, so they drop the whole inventory snapshot of owner [{}]"),
            InInventory, InItem,
            UCk_Utils_ContextOwner_UE::Has(InItem) ? UCk_Utils_ContextOwner_UE::Get_ContextOwner(InItem) : FCk_Handle{},
            UCk_Utils_EntityLifetime_UE::Get_LifetimeOwner(InInventory))
        {
            const auto ContextOwner = UCk_Utils_ContextOwner_UE::Has(InItem) ? UCk_Utils_ContextOwner_UE::Get_ContextOwner(InItem) : FCk_Handle{};
            const auto LifetimeOwner = UCk_Utils_EntityLifetime_UE::Get_LifetimeOwner(InInventory);
            const auto* Definition = InItem.Has<FFragment_InventoryItem>() ? UCk_Utils_Item_UE::Get_Definition(InItem) : nullptr;
            const auto* OwnerScript = ck::IsValid(LifetimeOwner, ck::IsValid_Policy_IncludePendingKill{}) && LifetimeOwner.Has<FFragment_EntityScript>()
                ? LifetimeOwner.Get<FFragment_EntityScript, ck::IsValid_Policy_IncludePendingKill>().Get_Script().Get()
                : nullptr;

            ck::inventory::Display(
                TEXT("[DriverlessItem] inventory=[{}] inventory-name=[{}] item=[{}] definition=[{}] context-owner=[{}] owner=[{}] owner-script=[{}]"),
                InInventory, InInventory.Get<FFragment_Inventory_Params>().Get_Name(), InItem,
                ck::IsValid(Definition) ? Definition->GetName() : FString{TEXT("none")},
                ContextOwner, LifetimeOwner, ck::IsValid(OwnerScript) ? OwnerScript->GetClass()->GetName() : FString{TEXT("none")});

            InItem.Add<FTag_InventoryItem_MissingReplicationDriverReported>();
        }
    }
}

// --------------------------------------------------------------------------------------------------------------------

namespace ck
{
    auto
        FProcessor_Inventory_FireSignals::
        ForEachEntity(
            TimeType /*InDeltaT*/,
            HandleType InHandle,
            const FFragment_Inventory_Params& /*InParams*/,
            FFragment_Inventory_PreviousItems& InPreviousItems) -> void
    {
        const auto CurrentItems = UCk_Utils_Inventory_UE::RecordOfInventoryItems_Utils::Get_ValidEntries(InHandle);
        const auto& PreviousItems = InPreviousItems.Get_Items();

        const auto ItemsAdded   = algo::Except(CurrentItems, PreviousItems);
        const auto ItemsRemoved = algo::Except(PreviousItems, CurrentItems);

        if (NOT ItemsAdded.IsEmpty() || NOT ItemsRemoved.IsEmpty())
        {
            UCk_Utils_Inventory_UE::Request_TryReplicateInventory(InHandle);

            UUtils_Signal_Inventory_OnItemsChanged::Broadcast(
                InHandle,
                MakePayload(InHandle, ItemsAdded, ItemsRemoved));
        }

        InPreviousItems._Items = CurrentItems;
        InHandle.Remove<FTag_Inventory_MayHaveChanged>();
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_Inventory_MassTransfer_Churn::
        ForEachEntity(
            TimeType InDeltaT,
            HandleType InHandle,
            FFragment_Inventory_MassTransfer_InFlight& InFlight)
        -> void
    {
        FCk_Handle Base  = InHandle;
        auto&      Pacer = Base.AddOrGet<ck::FFragment_PacedWork>(
            InFlight.Get_StepsPerPass(), InFlight.Get_MaxStepsPerFrame());

        // Copied before the drain: RunPacedSteps removes the fragment on Done, and the completion
        // delegate is fired after that removal.
        const auto CompletionDelegate = InFlight.Get_CompletionDelegate();

        auto Finish = FFinishSnapshot{};

        // The in-flight fragment IS the dirty marker; RunPacedSteps removes it on Done. The completing
        // step snapshots the result into Finish BEFORE that removal — never read InFlight past Done.
        const auto Done = ck::RunPacedSteps<FFragment_Inventory_MassTransfer_InFlight>(
            Base, Pacer, InDeltaT, [&]() -> ck::EPacedStepResult { return DoOneStep(InHandle, InFlight, Finish); });

        if (NOT Done)
        { return; }

        Base.Try_Remove<ck::FFragment_PacedWork>();

        UUtils_Signal_Inventory_MassTransfer_OnComplete::Broadcast(
            InHandle, MakePayload(InHandle, Finish.Result, Finish.Units, Finish.Fully, Finish.Failed));

        CompletionDelegate.ExecuteIfBound(InHandle,
            inventory_handlers::ToCompletionResult(Finish.Result));

        UCk_Utils_EntityLifetime_UE::Request_DestroyEntity(InHandle);
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_Inventory_MassTransfer_Churn::
        DoOneStep(
            FCk_Handle InOperation,
            FFragment_Inventory_MassTransfer_InFlight& InFlight,
            FFinishSnapshot& OutFinish)
        -> ck::EPacedStepResult
    {
        if (InFlight._StepSubmitted)
        { return ck::EPacedStepResult::Continue; }

        const auto Get_IsStillInSources = [&](const FCk_Handle_Item& InItem) -> bool
        {
            if (ck::Is_NOT_Valid(InItem))
            { return false; }

            const auto Parent = UCk_Utils_Item_UE::Get_ParentInventory(InItem);
            return ck::IsValid(Parent) && InFlight._Sources.Contains(Parent);
        };

        // Another system can destroy or take an item mid-op; one that left the sources is no longer ours to move.
        while (InFlight._Cursor < InFlight._Pending.Num()
            && NOT Get_IsStillInSources(InFlight._Pending[InFlight._Cursor]))
        {
            ++InFlight._ItemsNoLongerInSources;
            ++InFlight._Cursor;
        }

        if (InFlight._Cursor >= InFlight._Pending.Num())
        {
            if (InFlight._ItemsNoLongerInSources > 0)
            {
                ck::inventory::Log(
                    TEXT("MassTransfer [{}]: [{}] of [{}] item(s) were merged, destroyed or taken out of the [{}] requested source(s) (first [{}]) before their step; this operation left them alone"),
                    InOperation, InFlight._ItemsNoLongerInSources, InFlight._Pending.Num(), InFlight._Sources.Num(), InFlight._Sources[0]);
            }

            OutFinish = ComputeFinish(InFlight);
            return ck::EPacedStepResult::Done;
        }

        auto Item   = InFlight._Pending[InFlight._Cursor];
        auto Source = UCk_Utils_Item_UE::Get_ParentInventory(Item);

        // Get_CanAcceptItem rejects the item's own current inventory, so a candidate that is also a
        // source never resolves as the target for an item it already holds.
        auto Target = UCk_Utils_ItemResolution_UE::ResolveBestTransferTarget(Item, InFlight._TargetResolution);

        if (ck::Is_NOT_Valid(Target))
        {
            ++InFlight._ItemsFailed;
            ++InFlight._Cursor;
            return ck::EPacedStepResult::Continue;
        }

        auto Submission = FInventoryOperation_Submission{};
        Submission.Ordinal = InFlight._SubmissionOrdinal;
        Submission.Source = Source;
        Submission.Participants.Add(Source);
        Submission.Participants.Add(Target);
        Submission.Operation = FInventoryOperation_MassTransferStep{InOperation, Item, Source, Target};

        InFlight._StepSubmitted = inventory_operation_coordinator::Submit(
            InOperation, MoveTemp(Submission));
        if (InFlight._StepSubmitted)
        {
            // The first step retains the public request's ordinal. Later paced steps rejoin the
            // coordinator at the tail so a long MassTransfer cannot starve newer endpoint work.
            InFlight._SubmissionOrdinal = 0;
        }

        return ck::EPacedStepResult::Continue;
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_Inventory_MassTransfer_Churn::
        ExecuteQueuedStep(
            FCk_Handle InOperation,
            FFragment_Inventory_MassTransfer_InFlight& InFlight,
            FCk_Handle_Item InItem,
            FCk_Handle_Inventory InSource,
            FCk_Handle_Inventory InTarget) -> void
    {
        auto Item   = InItem;
        auto Source = InSource;
        auto Target = InTarget;

        // The item can leave the source while its step waits for admission. The cursor stays put, so
        // DoOneStep decides again: skip it, or resubmit from the requested source that holds it now.
        if (ck::Is_NOT_Valid(Item) || UCk_Utils_Item_UE::Get_ParentInventory(Item) != Source)
        {
            ck::inventory::Log(TEXT("MassTransfer [{}]: Item [{}] left source [{}] while its step was queued; re-evaluating it"),
                InOperation, Item, Source);
            return;
        }

        const auto Units = inventory_handlers::ExecuteTransferNow(
            Item, Source, Target, InFlight._TargetResolution.Get_AddPolicy());

        if (Units > 0)
        {
            InFlight._UnitsMoved  += Units;
            InFlight._AnyUnitMoved = true;

            const auto ItemLeftSource = ck::Is_NOT_Valid(Item)
                || ck::Is_NOT_Valid(Source)
                || NOT UCk_Utils_Inventory_UE::Get_ContainsItem(Source, Item);
            if (ItemLeftSource)
            { ++InFlight._ItemsFullyMoved; }
        }
        else
        {
            ++InFlight._ItemsFailed;
        }

        ++InFlight._Cursor;
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_Inventory_MassTransfer_Churn::
        ComputeFinish(
            const FFragment_Inventory_MassTransfer_InFlight& InFlight)
        -> FFinishSnapshot
    {
        auto Out = FFinishSnapshot{};
        Out.Units  = InFlight._UnitsMoved;
        Out.Fully  = InFlight._ItemsFullyMoved;
        Out.Failed = InFlight._ItemsFailed;

        if (NOT InFlight._AnyUnitMoved && InFlight._ItemsFailed == 0)
        { Out.Result = ECk_Inventory_MassTransfer_Result::Failed_NothingToTransfer; }
        else if (NOT InFlight._AnyUnitMoved)
        { Out.Result = ECk_Inventory_MassTransfer_Result::Failed_NoCandidateAccepts; }
        else if (InFlight._ItemsFailed == 0)
        { Out.Result = ECk_Inventory_MassTransfer_Result::Success; }
        else
        { Out.Result = ECk_Inventory_MassTransfer_Result::Success_Partial; }

        return Out;
    }

    // --------------------------------------------------------------------------------------------------------------------

    auto
        FProcessor_Inventory_MassTransfer_CancelOnEndPlay::
        ForEachEntity(
            TimeType,
            HandleType InHandle,
            const FFragment_Inventory_MassTransfer_InFlight& InFlight)
        -> void
    {
        UUtils_Signal_Inventory_MassTransfer_OnComplete::Broadcast(
            InHandle, MakePayload(InHandle,
                ECk_Inventory_MassTransfer_Result::Failed_OperationCancelled,
                InFlight.Get_UnitsMoved(), InFlight.Get_ItemsFullyMoved(), InFlight.Get_ItemsFailed()));

        InFlight.Get_CompletionDelegate().ExecuteIfBound(InHandle,
            ECk_Request_OperationResult::Failed_Cancelled);
    }

}

// --------------------------------------------------------------------------------------------------------------------
