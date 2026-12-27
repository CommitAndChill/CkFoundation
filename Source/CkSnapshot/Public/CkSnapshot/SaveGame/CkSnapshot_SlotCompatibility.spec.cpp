#include "CkSnapshot/SaveGame/CkSnapshot_SaveGame.h"

#include "CkSnapshot/SaveGame/CkSnapshot_SlotMeta.h"
#include "CkEcs/Snapshot/CkSnapshot_Archive.h"

#include "Kismet/GameplayStatics.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "UObject/FortniteMainBranchObjectVersion.h"

#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"

#if WITH_DEV_AUTOMATION_TESTS

// --------------------------------------------------------------------------------------------------------------------

namespace ck_snapshot_slot_compat_spec
{
    constexpr auto UserIndex = 0;

    // Deliberately not a name any game would pick, so a failed cleanup cannot shadow a real slot.
    const auto SpecSlotName = FName{TEXT("ck.spec.slotcompat")};
}

// --------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Snapshot_SlotCompatibility_AbsentSlot,
    "Ck.CkSnapshot.SlotCompatibility.AbsentSlot",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCkTest_Snapshot_SlotCompatibility_AbsentSlot::RunTest(const FString&)
{
    using namespace ck_snapshot_slot_compat_spec;

    TestFalse(TEXT("An absent slot holds no compatible save"),
        ck::snapshot::Get_SlotHoldsCompatibleSave(SpecSlotName, UserIndex));

    return true;
}

// --------------------------------------------------------------------------------------------------------------------

// The exact shape a legacy SPUD-era save has: a file the platform save system reports as EXISTING, whose bytes are
// not an engine save envelope at all. Existence saying "occupied" while the load gate says "no" is the undead-slot
// trap this predicate exists to close.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Snapshot_SlotCompatibility_ForeignFile,
    "Ck.CkSnapshot.SlotCompatibility.ForeignFile",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCkTest_Snapshot_SlotCompatibility_ForeignFile::RunTest(const FString&)
{
    using namespace ck_snapshot_slot_compat_spec;

    auto ForeignBytes = TArray<uint8>{};
    for (const auto Char : FString{TEXT("SPUD-this-is-not-an-engine-save-envelope")})
    { ForeignBytes.Add(static_cast<uint8>(Char)); }

    if (NOT TestTrue(TEXT("The foreign bytes write to the slot"),
            UGameplayStatics::SaveDataToSlot(ForeignBytes, SpecSlotName.ToString(), UserIndex)))
    { return false; }

    ON_SCOPE_EXIT { UGameplayStatics::DeleteGameInSlot(SpecSlotName.ToString(), UserIndex); };

    TestTrue(TEXT("Existence still reports the slot occupied — that is the trap"),
        UGameplayStatics::DoesSaveGameExist(SpecSlotName.ToString(), UserIndex));

    TestFalse(TEXT("A foreign file is not a compatible save"),
        ck::snapshot::Get_SlotHoldsCompatibleSave(SpecSlotName, UserIndex));

    return true;
}

// --------------------------------------------------------------------------------------------------------------------

// A valid engine envelope of the WRONG USaveGame class (the sidecar class doubles as a convenient foreign class):
// the envelope parses, the cast is what must refuse it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Snapshot_SlotCompatibility_ForeignSaveGameClass,
    "Ck.CkSnapshot.SlotCompatibility.ForeignSaveGameClass",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCkTest_Snapshot_SlotCompatibility_ForeignSaveGameClass::RunTest(const FString&)
{
    using namespace ck_snapshot_slot_compat_spec;

    auto* Foreign = Cast<UCk_Snapshot_SlotMetaSaveGame>(
        UGameplayStatics::CreateSaveGameObject(UCk_Snapshot_SlotMetaSaveGame::StaticClass()));

    if (NOT TestNotNull(TEXT("The foreign-class SaveGame object is created"), Foreign))
    { return false; }

    if (NOT TestTrue(TEXT("The foreign-class SaveGame writes to the slot"),
            UGameplayStatics::SaveGameToSlot(Foreign, SpecSlotName.ToString(), UserIndex)))
    { return false; }

    ON_SCOPE_EXIT { UGameplayStatics::DeleteGameInSlot(SpecSlotName.ToString(), UserIndex); };

    TestFalse(TEXT("A different USaveGame class is not a compatible save"),
        ck::snapshot::Get_SlotHoldsCompatibleSave(SpecSlotName, UserIndex));

    return true;
}

// --------------------------------------------------------------------------------------------------------------------

// The version/payload half of the gate, exercised through a genuine slot round-trip: stale format version and empty
// payload each refuse; a current-version save with a payload accepts.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Snapshot_SlotCompatibility_PayloadGate,
    "Ck.CkSnapshot.SlotCompatibility.PayloadGate",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCkTest_Snapshot_SlotCompatibility_PayloadGate::RunTest(const FString&)
{
    using namespace ck_snapshot_slot_compat_spec;

    ON_SCOPE_EXIT { UGameplayStatics::DeleteGameInSlot(SpecSlotName.ToString(), UserIndex); };

    const auto WriteSlot = [&](uint16 InFormatVersion, TArray<uint8> InPayloadBytes) -> bool
    {
        auto* SaveGame = Cast<UCk_Snapshot_SaveGame>(
            UGameplayStatics::CreateSaveGameObject(UCk_Snapshot_SaveGame::StaticClass()));

        if (NOT TestNotNull(TEXT("The CkSnapshot SaveGame object is created"), SaveGame))
        { return false; }

        SaveGame->_HeaderV3.Set_FormatVersion(InFormatVersion);
        SaveGame->_SnapshotBytesV3 = MoveTemp(InPayloadBytes);

        return TestTrue(TEXT("The CkSnapshot SaveGame writes to the slot"),
            UGameplayStatics::SaveGameToSlot(SaveGame, SpecSlotName.ToString(), UserIndex));
    };

    if (NOT WriteSlot(FCk_Snapshot_HeaderV3::CurrentFormatVersion - 1, TArray<uint8>{1, 2, 3}))
    { return false; }
    TestFalse(TEXT("A stale format version is not compatible"),
        ck::snapshot::Get_SlotHoldsCompatibleSave(SpecSlotName, UserIndex));

    if (NOT WriteSlot(FCk_Snapshot_HeaderV3::CurrentFormatVersion, TArray<uint8>{}))
    { return false; }
    TestFalse(TEXT("An empty payload is not compatible"),
        ck::snapshot::Get_SlotHoldsCompatibleSave(SpecSlotName, UserIndex));

    if (NOT WriteSlot(FCk_Snapshot_HeaderV3::CurrentFormatVersion, TArray<uint8>{1, 2, 3}))
    { return false; }
    TestTrue(TEXT("A current-version save with a payload is compatible"),
        ck::snapshot::Get_SlotHoldsCompatibleSave(SpecSlotName, UserIndex));

    return true;
}

// --------------------------------------------------------------------------------------------------------------------

// FText gained a trailing editor-only FString. A reader using the process version instead of
// the envelope will consume the first bytes of the following property as a string length.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Snapshot_NestedVersions,
    "Ck.Snapshot.V3.NestedArchiveVersions",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCkTest_Snapshot_NestedVersions::RunTest(const FString&)
{
    const auto& Key = FFortniteMainBranchObjectVersion::GUID;
    const auto OldVersion = 225; // UE 5.7.4
    auto Bytes = TArray<uint8>{};
    auto Writer = FMemoryWriter{Bytes, true};
    auto Save = FObjectAndNameAsStringProxyArchive{Writer, false};
    Save.SetCustomVersion(Key, OldVersion, NAME_None);
    Save.SetShouldSkipUpdateCustomVersion(true);
    auto Original = NSLOCTEXT("CkSnapshot", "NestedVersion", "Saved text");
    auto NextField = int32{0};
    static_cast<FArchive&>(Save) << Original << NextField;
    TestEqual(TEXT("The fixture uses the old text layout"), Save.CustomVer(Key), OldVersion);

    auto Envelope = FMemoryReader{Bytes, true};
    Envelope.SetCustomVersions(Save.GetCustomVersions());
    auto Versions = MakeShared<FCk_Snapshot_ArchiveVersions>(Envelope);
    auto Reader = ck::snapshot::FSnapshotReader{Bytes, Versions};
    auto Load = FObjectAndNameAsStringProxyArchive{Reader, false};
    TestEqual(TEXT("Nested proxy inherits the writer version"), Load.CustomVer(Key), OldVersion);
    TestTrue(TEXT("Reader borrows the envelope versions"), &Load.GetCustomVersions() == &Versions->_Custom);
    auto Restored = FText{};
    auto Tail = int32{-1};
    static_cast<FArchive&>(Load) << Restored << Tail;
    TestFalse(TEXT("Text and following field fit"), Load.IsError());
    TestEqual(TEXT("Text survives"), Restored.ToString(), Original.ToString());
    TestEqual(TEXT("Next field survives"), Tail, NextField);
    TestEqual(TEXT("Read the entire payload"), Reader.Tell(), static_cast<int64>(Bytes.Num()));

    auto Current = ck::snapshot::FSnapshotReader{Bytes, nullptr};
    auto Default = FMemoryReader{Bytes, true};
    TestEqual(TEXT("No stale versions leak into a new reader"), Current.CustomVer(Key), Default.CustomVer(Key));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
