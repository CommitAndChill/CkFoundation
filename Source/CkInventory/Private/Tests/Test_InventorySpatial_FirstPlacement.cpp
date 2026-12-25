#include "CkInventory/Inventory/Spatial/CkInventory_Spatial_Utils.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

#include "CkEcs/EntityLifetime/CkEntityLifetime_Utils.h"
#include "CkEcs/World/CkEcsWorld.h"
#include "CkGrid/2dGridSystem/Cell/Ck2dGridCell_Fragment.h"
#include "CkGrid/2dGridSystem/Grid/Ck2dGridSystem_Utils.h"
#include "CkGrid/CkGrid_Utils.h"
#include "CkInventory/Inventory/CkInventory_Fragment.h"
#include "CkInventory/Item/CkItem_Fragment.h"
#include "CkInventory/Item/CkItem_Utils.h"
#include "Misc/AutomationTest.h"

// --------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_InventorySpatial_FirstPlacement,
    "Ck.Inventory.Spatial.PlacementPolicy.FirstPlacementRotationOrder",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

auto
    FCkTest_InventorySpatial_FirstPlacement::
    RunTest(const FString&)
    -> bool
{
    auto World = ck::FEcsWorld{};
    auto Owner = UCk_Utils_EntityLifetime_UE::Request_CreateEntity(World.Get_Registry());
    auto Grid = UCk_Utils_2dGridSystem_UE::Create(Owner, FTransform::Identity,
        FCk_2dGridSystem_Spec{FIntPoint{3, 2}, FVector2D{1.0, 1.0}});
    if (NOT TestTrue(TEXT("Created a live grid"), ck::IsValid(Grid)))
    { return false; }

    Grid.Add<ck::FTag_Inventory_Spatial>();
    const auto Inventory = UCk_Utils_Inventory_Spatial_UE::Cast(Grid);
    auto Cells = TArray<FCk_Handle_2dGridCell>{};
    for (auto Index = 0; Index < 6; ++Index)
    {
        auto Cell = UCk_Utils_2dGridSystem_UE::Get_CellAt(Grid, FIntPoint{Index % 3, Index / 3});
        if (NOT TestTrue(TEXT("Slot exists"), ck::IsValid(Cell)))
        { return false; }
        ck::TUtils_InventorySlot_ItemRef::Clear(Cell);
        Cells.Add(Cell);
    }

    auto Blocker = UCk_Utils_EntityLifetime_UE::Request_CreateEntity(World.Get_Registry());
    Blocker.Add<ck::FFragment_InventoryItem>();
    const auto Occupant = UCk_Utils_Item_UE::Cast(Blocker);
    if (NOT TestTrue(TEXT("Inventory and occupant composed"), ck::IsValid(Inventory) && ck::IsValid(Occupant)))
    { return false; }

    // Exhaust each nonempty 2x2 footprint against each 3x2 occupancy. The first rotation wins,
    // then row and column, including when a later rotation would fit at an earlier coordinate.
    for (auto Mask = 1; Mask < 16; ++Mask)
    {
        auto Shape = UCk_Utils_2dGridSystem_UE::Create(Owner, FTransform::Identity,
            FCk_2dGridSystem_Spec{FIntPoint{2, 2}, FVector2D{1.0, 1.0}});
        if (NOT TestTrue(TEXT("Created the item grid"), ck::IsValid(Shape)))
        { return false; }

        Shape.Add<ck::FFragment_InventoryItem>();
        const auto Item = UCk_Utils_Item_UE::Cast(Shape);
        if (NOT TestTrue(TEXT("Item composed"), ck::IsValid(Item)))
        { return false; }

        auto Offsets = TArray<FIntPoint>{};
        for (auto Index = 0; Index < 4; ++Index)
        {
            const auto Point = FIntPoint{Index % 2, Index / 2};
            auto Cell = UCk_Utils_2dGridSystem_UE::Get_CellAt(Shape, Point);
            if (NOT TestTrue(TEXT("Shape cell exists"), ck::IsValid(Cell)))
            { return false; }
            if (Mask & (1 << Index))
            { Offsets.Add(Point); }
            else
            { Cell.Add<ck::FTag_2dGridCell_Disabled>(); }
        }

        for (auto Occupied = 0; Occupied < 64; ++Occupied)
        {
            for (auto Index = 0; Index < Cells.Num(); ++Index)
            {
                if (Occupied & (1 << Index))
                { ck::TUtils_InventorySlot_ItemRef::AddOrReplace(Cells[Index], Occupant); }
                else
                { ck::TUtils_InventorySlot_ItemRef::Clear(Cells[Index]); }
            }

            auto Expected = FCk_SpatialPlacementResult::Failed();
            for (const auto Rotation : {ECk_CardinalRotation::None, ECk_CardinalRotation::Quarter,
                                        ECk_CardinalRotation::Half, ECk_CardinalRotation::ThreeQuarter})
            {
                const auto Rotated = UCk_Utils_Grid2D_UE::Get_RotatedShape(Offsets, Rotation);
                for (auto Index = 0; Index < 6; ++Index)
                {
                    const auto Origin = FIntPoint{Index % 3, Index / 3};
                    if (Rotated.ContainsByPredicate([&](const auto& Offset)
                    {
                        const auto Cell = Origin + Offset;
                        return Cell.X < 0 || Cell.Y < 0 || Cell.X >= 3 || Cell.Y >= 2 ||
                            (Occupied & (1 << (Cell.X + Cell.Y * 3)));
                    }))
                    { continue; }
                    Expected = FCk_SpatialPlacementResult::Success(Origin, Rotation);
                    break;
                }
                if (Expected.Get_Succeeded())
                { break; }
            }

            const auto Actual = UCk_Utils_Inventory_Spatial_UE::Get_FirstAvailablePlacement(Inventory, Item);
            if (NOT TestTrue(FString::Printf(TEXT("Footprint %d, occupied %d"), Mask, Occupied),
                Actual.Get_Succeeded() == Expected.Get_Succeeded() &&
                Actual.Get_Coordinate() == Expected.Get_Coordinate() &&
                Actual.Get_Rotation() == Expected.Get_Rotation()))
            { return false; }
        }
    }
    return true;
}

#endif
