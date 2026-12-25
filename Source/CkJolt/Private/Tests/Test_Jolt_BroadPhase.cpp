#include <Misc/AutomationTest.h>

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

#include "CkJolt/CkJolt_Utils.h"
#include "CkJolt/CollisionLayers/CkJoltCollisionLayerTable.h"
#include "CkJolt/CollisionLayers/CkJoltCollisionLayer_Utils.h"

#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/AABoxCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>

namespace ck_jolt_broadphase_test
{
    struct FContacts final : JPH::ContactListener
    {
        TSet<uint32> _Hits;

        auto
        OnContactAdded(
            const JPH::Body& InFirst,
            const JPH::Body& InSecond,
            const JPH::ContactManifold&,
            JPH::ContactSettings&) -> void override
        {
            _Hits.Emplace(InFirst.GetID().GetIndexAndSequenceNumber());
            _Hits.Emplace(InSecond.GetID().GetIndexAndSequenceNumber());
        }
    };

    struct FWorld
    {
        ck::jolt::FCk_Jolt_ScopedGlobalInit _Init;
        ck::jolt::FCk_Jolt_CollisionLayerTable _Layers;
        ck::jolt::FCk_Jolt_BroadPhaseLayerInterface_Table _BroadPhase{_Layers};
        ck::jolt::FCk_Jolt_ObjectVsBroadPhaseLayerFilter_Table _BroadFilter{_Layers};
        ck::jolt::FCk_Jolt_ObjectLayerPairFilter_Table _PairFilter{_Layers};
        JPH::PhysicsSystem _Physics;
        TArray<JPH::BodyID> _Bodies;
        TMap<uint32, float> _LeadingFaces;

        FWorld()
        {
            _Layers.Build_FromCollisionProfiles();
            _Physics.Init(2048, 0, 1024, 1024, _BroadPhase, _BroadFilter, _PairFilter);
        }

        ~FWorld()
        {
            if (_Bodies.IsEmpty())
            { return; }

            auto& Interface = _Physics.GetBodyInterface();
            Interface.RemoveBodies(_Bodies.GetData(), _Bodies.Num());
            Interface.DestroyBodies(_Bodies.GetData(), _Bodies.Num());
        }

        auto
        Add_Boxes(
            int32 InCount,
            float InStart,
            float InSpacing,
            float InHalfExtent,
            bool InOneBatch) -> bool
        {
            const auto Signature = ck::jolt::TryDerive_SignatureFromProfile(
                FName{TEXT("BlockAll")}, ECk_Jolt_BodyDomain::Static);

            if (NOT Signature.IsSet())
            { return false; }

            auto& Interface = _Physics.GetBodyInterface();
            const auto Layer = JPH::ObjectLayer{_Layers.Get_OrRegisterLayer(*Signature)};
            if (Layer == JPH::cObjectLayerInvalid)
            { return false; }

            const auto Shape = JPH::Ref<JPH::BoxShape>{new JPH::BoxShape{
                JPH::Vec3::sReplicate(InHalfExtent), 0.0f}};
            auto Batch = TArray<JPH::BodyID>{};

            const auto Finish = [&]()
            {
                const auto State = Interface.AddBodiesPrepare(Batch.GetData(), Batch.Num());
                Interface.AddBodiesFinalize(Batch.GetData(), Batch.Num(), State, JPH::EActivation::DontActivate);
                Batch.Reset();
            };

            for (auto Index = 0; Index < InCount; ++Index)
            {
                const auto Position = JPH::RVec3{InStart + InSpacing * Index, 0.0f, 0.0f};
                const auto Settings = JPH::BodyCreationSettings{
                    Shape.GetPtr(), Position, JPH::Quat::sIdentity(), JPH::EMotionType::Static, Layer};
                auto* Body = Interface.CreateBody(Settings);

                if (Body == nullptr)
                {
                    if (NOT Batch.IsEmpty())
                    { Finish(); }

                    return false;
                }

                _Bodies.Emplace(Body->GetID());
                _LeadingFaces.Emplace(Body->GetID().GetIndexAndSequenceNumber(), Position.GetX() - InHalfExtent);
                Batch.Emplace(Body->GetID());

                if (NOT InOneBatch)
                { Finish(); }
            }

            if (NOT Batch.IsEmpty())
            { Finish(); }

            return true;
        }

        auto
        Add_Mover(
            float InStart,
            float InSpeed) -> JPH::BodyID
        {
            const auto Signature = ck::jolt::TryDerive_SignatureFromProfile(
                FName{TEXT("BlockAll")}, ECk_Jolt_BodyDomain::Dynamic);

            if (NOT Signature.IsSet())
            { return {}; }

            const auto Layer = JPH::ObjectLayer{_Layers.Get_OrRegisterLayer(*Signature)};
            if (Layer == JPH::cObjectLayerInvalid)
            { return {}; }

            auto Settings = JPH::BodyCreationSettings{
                new JPH::BoxShape{JPH::Vec3::sReplicate(0.1f), 0.0f},
                JPH::RVec3{InStart, 0.0f, 0.0f}, JPH::Quat::sIdentity(), JPH::EMotionType::Dynamic, Layer};
            Settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
            Settings.mLinearDamping = 0.0f;
            Settings.mGravityFactor = 0.0f;
            Settings.mLinearVelocity = JPH::Vec3{InSpeed, 0.0f, 0.0f};
            const auto Id = _Physics.GetBodyInterface().CreateAndAddBody(Settings, JPH::EActivation::Activate);

            if (NOT Id.IsInvalid())
            { _Bodies.Emplace(Id); }

            return Id;
        }

        auto
        Check_Query(
            FAutomationTestBase& InTest,
            const FString& InCase) const -> void
        {
            const auto& Query = _Physics.GetBroadPhaseQuery();
            if (_Bodies.IsEmpty())
            {
                InTest.AddError(InCase + TEXT(" missing fixture bodies"));
                return;
            }

            auto Sweep = JPH::AABoxCast{};
            Sweep.mBox = JPH::AABox{JPH::Vec3{-2.0f, -0.1f, -0.1f}, JPH::Vec3{-1.8f, 0.1f, 0.1f}};
            Sweep.mDirection = JPH::Vec3{1100.0f, 0.0f, 0.0f};
            auto All = JPH::AllHitCollisionCollector<JPH::CastShapeBodyCollector>{};
            Query.CastAABox(Sweep, All);

            const auto CheckHits = [&](const auto& InHits, float InStart, const FString& InLabel)
            {
                auto Missing = _LeadingFaces;
                auto Mismatches = 0;
                for (const auto& Hit : InHits)
                {
                    auto Face = 0.0f;
                    if (NOT Missing.RemoveAndCopyValue(Hit.mBodyID.GetIndexAndSequenceNumber(), Face) ||
                        NOT FMath::IsNearlyEqual(Hit.mFraction, (Face - InStart) / 1100.0f, 0.00001f))
                    { ++Mismatches; }
                }
                InTest.TestEqual(InLabel + TEXT(" hit count"), static_cast<int32>(InHits.size()), _Bodies.Num());
                InTest.TestEqual(InLabel + TEXT(" omitted bodies"), Missing.Num(), 0);
                InTest.TestEqual(InLabel + TEXT(" wrong fractions or unexpected bodies"), Mismatches, 0);
            };
            CheckHits(All.mHits, -1.8f, InCase + TEXT(" sweep"));
            auto Rays = JPH::AllHitCollisionCollector<JPH::RayCastBodyCollector>{};
            Query.CastRay(JPH::RayCast{JPH::Vec3{-2.0f, 0.0f, 0.0f}, Sweep.mDirection}, Rays);
            CheckHits(Rays.mHits, -2.0f, InCase + TEXT(" ray"));

            auto Closest = JPH::ClosestHitCollisionCollector<JPH::CastShapeBodyCollector>{};
            Query.CastAABox(Sweep, Closest);
            InTest.TestTrue(InCase + TEXT(" first obstacle"),
                Closest.HadHit() && Closest.mHit.mBodyID == _Bodies[0]);

            auto Overlap = JPH::AllHitCollisionCollector<JPH::CollideShapeBodyCollector>{};
            Query.CollideAABox(JPH::AABox{JPH::Vec3{-2.0f, -1.0f, -1.0f}, JPH::Vec3{1090.0f, 1.0f, 1.0f}}, Overlap);
            InTest.TestEqual(InCase + TEXT(" overlap count"), static_cast<int32>(Overlap.mHits.size()), _Bodies.Num());
        }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Jolt_BulkRegistration,
    "Ck.Jolt.BroadPhase.BulkRegistration",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

auto
    FCkTest_Jolt_BulkRegistration::
    RunTest(const FString&) -> bool
{
    // Check all additions before the next physics step, as during reconstruction of a populated world.
    for (const auto Batch : {true, false})
    {
        auto World = MakeUnique<ck_jolt_broadphase_test::FWorld>();

        if (NOT TestTrue(TEXT("Created 384 static fixtures"), World->Add_Boxes(384, 0.0f, 2.0f, 0.4f, Batch)))
        { return false; }

        World->Check_Query(*this, Batch ? TEXT("Batch") : TEXT("Separate registrations"));
        World->_Physics.OptimizeBroadPhase();
        World->Check_Query(*this, TEXT("Rebuilt"));
    }

    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Jolt_BurstCCD,
    "Ck.Jolt.BroadPhase.BurstCCD",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

auto
    FCkTest_Jolt_BurstCCD::
    RunTest(const FString&) -> bool
{
    // The static and dynamic layers take turns rebuilding. The next step can perform
    // continuous collision detection before it has rebuilt the newly expanded static tree.
    auto World = MakeUnique<ck_jolt_broadphase_test::FWorld>();
    auto Jobs = MakeUnique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
    auto Allocator = MakeUnique<JPH::TempAllocatorImpl>(8 * 1024 * 1024);
    const auto Step = [&]()
    {
        return World->_Physics.Update(1.0f / 60.0f, 1, Allocator.Get(), Jobs.Get()) == JPH::EPhysicsUpdateError::None;
    };

    if (NOT TestTrue(TEXT("First obstacle"), World->Add_Boxes(1, 0.0f, 0.0f, 0.005f, true)) ||
        NOT TestTrue(TEXT("Initial static step"), Step()) ||
        NOT TestTrue(TEXT("Register remaining fixtures"), World->Add_Boxes(191, 0.025f, 0.025f, 0.005f, false)))
    { return false; }

    const auto Mover = World->Add_Mover(-2.0f, 450.0f);
    if (NOT TestFalse(TEXT("Moving box created"), Mover.IsInvalid()))
    { return false; }

    auto Listener = ck_jolt_broadphase_test::FContacts{};
    World->_Physics.SetContactListener(&Listener);
    const auto Succeeded = Step();
    World->_Physics.SetContactListener(nullptr);
    if (NOT TestTrue(TEXT("CCD step"), Succeeded))
    { return false; }

    TestTrue(TEXT("Hit the first obstacle"), Listener._Hits.Contains(World->_Bodies[0].GetIndexAndSequenceNumber()));
    TestTrue(TEXT("Did not tunnel past the first box"), World->_Physics.GetBodyInterface().GetPosition(Mover).GetX() < 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FCkTest_Jolt_PartialRebuild,
    "Ck.Jolt.BroadPhase.PartialRebuild",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

auto
    FCkTest_Jolt_PartialRebuild::
    RunTest(const FString&) -> bool
{
    // Concentrated edits can retain nested subtrees between full optimizations.
    auto World = MakeUnique<ck_jolt_broadphase_test::FWorld>();
    auto Jobs = MakeUnique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
    auto Allocator = MakeUnique<JPH::TempAllocatorImpl>(8 * 1024 * 1024);

    if (NOT TestTrue(TEXT("Created the initial region"),
        World->Add_Boxes(1023, 0.0f, 1.0f, 0.1f, true) && World->Add_Boxes(1, 1023.0f, 0.0f, 0.49f, true)))
    { return false; }

    World->_Physics.OptimizeBroadPhase();

    for (auto Tick = 0; Tick < 64; ++Tick)
    {
        if (NOT World->Add_Boxes(4, 1022.55f, 0.05f, 0.01f, false))
        {
            AddError(TEXT("Failed to insert the concentrated batch"));
            return false;
        }

        if (World->_Physics.Update(1.0f / 60.0f, 1, Allocator.Get(), Jobs.Get()) != JPH::EPhysicsUpdateError::None)
        {
            AddError(TEXT("Could not step the static tree"));
            return false;
        }
    }

    World->Check_Query(*this, TEXT("Repeated partial rebuilds"));
    // Place a dynamic shape inside the older region. Verify the pair finder sees it
    // even when a partial rebuild retained a deeply nested set of fixtures.
    const auto Original = World->_Bodies[1023];
    const auto Mover = World->Add_Mover(1022.625f, 0.0f);
    if (NOT TestFalse(TEXT("Created the dynamic probe"), Mover.IsInvalid()))
    { return false; }

    auto Listener = ck_jolt_broadphase_test::FContacts{};
    World->_Physics.SetContactListener(&Listener);
    const auto Result = World->_Physics.Update(1.0f / 60.0f, 1, Allocator.Get(), Jobs.Get());
    World->_Physics.SetContactListener(nullptr);
    if (NOT TestTrue(TEXT("Contact step"), Result == JPH::EPhysicsUpdateError::None))
    { return false; }

    TestTrue(TEXT("Contact with the original obstacle"), Listener._Hits.Contains(Original.GetIndexAndSequenceNumber()));

    auto& Interface = World->_Physics.GetBodyInterface();
    Interface.RemoveBody(Mover);
    Interface.DestroyBody(Mover);
    World->_Bodies.Pop(EAllowShrinking::No);
    World->_Physics.OptimizeBroadPhase();
    World->Check_Query(*this, TEXT("Full rebuild"));
    return true;
}

#endif
