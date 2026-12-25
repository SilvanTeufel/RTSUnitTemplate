// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// Characterization tests (22.12.2026): they pin the CURRENT behaviour of pure helpers that the code-quality
// refactoring moves between files/headers (Docs/CodeQualitaet_Plan_2026-12-22.md). A failure after a refactoring
// step means behaviour changed - not that the old behaviour was "wrong".

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "HAL/IConsoleManager.h"
#include "Engine/World.h"
#include "MassEntityManager.h"
#include "MassEntitySubsystem.h"
#include "MassCommonFragments.h"
#include "Mass/UnitMassTag.h"
#include "Core/RTSUnitGeometry.h"
#include "System/RTSBuildingGapSubsystem.h"
#include "Core/RTSAssignmentSolver.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace RTSCharacterization
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

// ---------------------------------------------------------------------------------------------------------------------
// Replicated tag bits: the bit layout is a wire format between server and client. It must never change by accident.
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSTagBitLayoutTest, "RTSUnitTemplate.Characterization.TagBitLayout", RTSCharacterization::TestFlags)

bool FRTSTagBitLayoutTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("Dead"), UnitTagBits::Dead, 1u << 0);
	TestEqual(TEXT("Rooted"), UnitTagBits::Rooted, 1u << 1);
	TestEqual(TEXT("Casting"), UnitTagBits::Casting, 1u << 2);
	TestEqual(TEXT("Charging"), UnitTagBits::Charging, 1u << 3);
	TestEqual(TEXT("IsAttacked"), UnitTagBits::IsAttacked, 1u << 4);
	TestEqual(TEXT("Idle"), UnitTagBits::Idle, 1u << 5);
	TestEqual(TEXT("ContinuousAttack"), UnitTagBits::ContinuousAttack, 1u << 6);
	TestEqual(TEXT("Build"), UnitTagBits::Build, 1u << 7);
	TestEqual(TEXT("ResourceExtraction"), UnitTagBits::ResourceExtraction, 1u << 8);
	TestEqual(TEXT("GoToResource"), UnitTagBits::GoToResource, 1u << 9);
	TestEqual(TEXT("GoToBuild"), UnitTagBits::GoToBuild, 1u << 10);
	TestEqual(TEXT("GoToBase"), UnitTagBits::GoToBase, 1u << 11);
	TestEqual(TEXT("PatrolIdle"), UnitTagBits::PatrolIdle, 1u << 12);
	TestEqual(TEXT("PatrolRandom"), UnitTagBits::PatrolRandom, 1u << 13);
	TestEqual(TEXT("Patrol"), UnitTagBits::Patrol, 1u << 14);
	TestEqual(TEXT("YawFollow"), UnitTagBits::YawFollow, 1u << 15);
	TestEqual(TEXT("Pause"), UnitTagBits::Pause, 1u << 16);
	TestEqual(TEXT("Evasion"), UnitTagBits::Evasion, 1u << 17);
	TestEqual(TEXT("Detect"), UnitTagBits::Detect, 1u << 18);
	TestEqual(TEXT("StopMovement"), UnitTagBits::StopMovement, 1u << 19);
	TestEqual(TEXT("DisableObstacle"), UnitTagBits::DisableObstacle, 1u << 20);
	TestEqual(TEXT("GoToRepair"), UnitTagBits::GoToRepair, 1u << 21);
	TestEqual(TEXT("Repair"), UnitTagBits::Repair, 1u << 22);
	TestEqual(TEXT("StopXYMovement"), UnitTagBits::StopXYMovement, 1u << 23);
	TestEqual(TEXT("Frozen"), UnitTagBits::Frozen, 1u << 24);
	TestEqual(TEXT("SoftAvoidance"), UnitTagBits::SoftAvoidance, 1u << 25);
	TestEqual(TEXT("RotateToMouse"), UnitTagBits::RotateToMouse, 1u << 26);
	TestEqual(TEXT("RunAnimation"), UnitTagBits::RunAnimation, 1u << 27);
	return true;
}

// BuildReplicatedTagBits reads the entity's tags into exactly the bits above.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSBuildTagBitsTest, "RTSUnitTemplate.Characterization.BuildReplicatedTagBits", RTSCharacterization::TestFlags)

bool FRTSBuildTagBitsTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("World"), World))
	{
		return false;
	}
	UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!TestNotNull(TEXT("MassEntitySubsystem"), EntitySubsystem))
	{
		World->DestroyWorld(false);
		return false;
	}
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	TArray<const UScriptStruct*> FragmentTypes;
	FragmentTypes.Add(FTransformFragment::StaticStruct());
	const FMassArchetypeHandle Archetype = EntityManager.CreateArchetype(FragmentTypes);

	struct FCase
	{
		const UScriptStruct* Tag;
		uint32 Bit;
	};
	const FCase Cases[] = {
		{ FMassStateDeadTag::StaticStruct(), UnitTagBits::Dead },
		{ FMassStateRootedTag::StaticStruct(), UnitTagBits::Rooted },
		{ FMassStateCastingTag::StaticStruct(), UnitTagBits::Casting },
		{ FMassStateChargingTag::StaticStruct(), UnitTagBits::Charging },
		{ FMassStateIsAttackedTag::StaticStruct(), UnitTagBits::IsAttacked },
		{ FMassStateBuildTag::StaticStruct(), UnitTagBits::Build },
		{ FMassStateResourceExtractionTag::StaticStruct(), UnitTagBits::ResourceExtraction },
		{ FMassStateGoToResourceExtractionTag::StaticStruct(), UnitTagBits::GoToResource },
		{ FMassStateGoToBuildTag::StaticStruct(), UnitTagBits::GoToBuild },
		{ FMassStateGoToBaseTag::StaticStruct(), UnitTagBits::GoToBase },
		{ FMassStateGoToRepairTag::StaticStruct(), UnitTagBits::GoToRepair },
		{ FMassStateRepairTag::StaticStruct(), UnitTagBits::Repair },
		{ FMassStatePatrolIdleTag::StaticStruct(), UnitTagBits::PatrolIdle },
		{ FMassStatePatrolRandomTag::StaticStruct(), UnitTagBits::PatrolRandom },
		{ FMassStatePatrolTag::StaticStruct(), UnitTagBits::Patrol },
		{ FMassStatePauseTag::StaticStruct(), UnitTagBits::Pause },
		{ FMassStateEvasionTag::StaticStruct(), UnitTagBits::Evasion },
		{ FMassStateStopMovementTag::StaticStruct(), UnitTagBits::StopMovement },
		{ FMassStateFrozenTag::StaticStruct(), UnitTagBits::Frozen },
		{ FMassStateDisableObstacleTag::StaticStruct(), UnitTagBits::DisableObstacle },
		{ FMassStateStopXYMovementTag::StaticStruct(), UnitTagBits::StopXYMovement },
		{ FMassSoftAvoidanceTag::StaticStruct(), UnitTagBits::SoftAvoidance },
		{ FMassRotateToMouseTag::StaticStruct(), UnitTagBits::RotateToMouse },
		{ FRunAnimationTag::StaticStruct(), UnitTagBits::RunAnimation },
		{ FMassUnitYawFollowTag::StaticStruct(), UnitTagBits::YawFollow },
		{ FMassStateDetectTag::StaticStruct(), UnitTagBits::Detect },
		{ FMassStateIdleTag::StaticStruct(), UnitTagBits::Idle },
		{ FMassStateContinuousAttackTag::StaticStruct(), UnitTagBits::ContinuousAttack },
	};

	// One tag per entity -> exactly its bit.
	for (const FCase& Case : Cases)
	{
		const FMassEntityHandle Entity = EntityManager.CreateEntity(Archetype);
		EntityManager.AddTagToEntity(Entity, Case.Tag);
		TestEqual(FString::Printf(TEXT("Bits for %s"), *Case.Tag->GetName()), BuildReplicatedTagBits(EntityManager, Entity), Case.Bit);
		EntityManager.DestroyEntity(Entity);
	}

	// No tag -> no bit.
	{
		const FMassEntityHandle Entity = EntityManager.CreateEntity(Archetype);
		TestEqual(TEXT("Bits without tags"), BuildReplicatedTagBits(EntityManager, Entity), 0u);
		EntityManager.DestroyEntity(Entity);
	}

	World->DestroyWorld(false);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Shared unit geometry (hover pick, wall snap, energy wall path check).
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSUnitGeometryFootprintTest, "RTSUnitTemplate.Characterization.UnitGeometryFootprint", RTSCharacterization::TestFlags)

bool FRTSUnitGeometryFootprintTest::RunTest(const FString& Parameters)
{
	using namespace RTSUnitGeometry;
	const float Tolerance = 0.01f;

	// Box 200 x 100 at the origin.
	FShapeSet BoxOnly;
	BoxOnly.bValid = true;
	BoxOnly.bBox = true;
	BoxOnly.BoxCenter = FVector::ZeroVector;
	BoxOnly.BoxExtent = FVector(100.f, 50.f, 50.f);

	TestEqual(TEXT("Box: point inside"), DistanceToFootprint2D(BoxOnly, FVector2D(10.f, 10.f)), 0.f, Tolerance);
	TestEqual(TEXT("Box: point in front of +X face"), DistanceToFootprint2D(BoxOnly, FVector2D(200.f, 0.f)), 100.f, Tolerance);
	TestEqual(TEXT("Box: point beside +Y face"), DistanceToFootprint2D(BoxOnly, FVector2D(0.f, 80.f)), 30.f, Tolerance);
	TestEqual(TEXT("Box: point off the corner"), DistanceToFootprint2D(BoxOnly, FVector2D(130.f, 90.f)), 50.f, Tolerance);

	// Same box turned by 90 degrees: the long side now runs along Y.
	FShapeSet BoxTurned = BoxOnly;
	BoxTurned.BoxRotation = FQuat(FVector::UpVector, FMath::DegreesToRadians(90.f));
	TestEqual(TEXT("Turned box: point on +Y axis"), DistanceToFootprint2D(BoxTurned, FVector2D(0.f, 200.f)), 100.f, Tolerance);
	TestEqual(TEXT("Turned box: point on +X axis"), DistanceToFootprint2D(BoxTurned, FVector2D(80.f, 0.f)), 30.f, Tolerance);

	// Capsule radius 40 at (300, 0): shapes combine with OR, the nearest one wins.
	FShapeSet Combined = BoxOnly;
	Combined.bCapsule = true;
	Combined.CapsuleCenter = FVector(300.f, 0.f, 0.f);
	Combined.CapsuleRadius = 40.f;
	Combined.CapsuleHalfHeight = 80.f;
	TestEqual(TEXT("Combined: nearest is the capsule"), DistanceToFootprint2D(Combined, FVector2D(400.f, 0.f)), 60.f, Tolerance);
	TestEqual(TEXT("Combined: nearest is the box"), DistanceToFootprint2D(Combined, FVector2D(-150.f, 0.f)), 50.f, Tolerance);

	// Segment distance: a line parallel to the long side, 200 away from the centre.
	TestEqual(TEXT("Box: parallel segment"), SegmentDistanceToFootprint2D(BoxOnly, FVector2D(-500.f, 200.f), FVector2D(500.f, 200.f)), 150.f, Tolerance);
	TestEqual(TEXT("Box: segment crossing the box"), SegmentDistanceToFootprint2D(BoxOnly, FVector2D(-500.f, 0.f), FVector2D(500.f, 0.f)), 0.f, Tolerance);
	TestEqual(TEXT("Capsule: segment passing at 100"), SegmentDistanceToFootprint2D(Combined, FVector2D(400.f, -500.f), FVector2D(400.f, 500.f)), 60.f, Tolerance);

	// Nothing set -> "infinitely far".
	FShapeSet Empty;
	TestTrue(TEXT("Empty set is far away"), DistanceToFootprint2D(Empty, FVector2D::ZeroVector) > 1.0e30f);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Building gaps: pass class per unit width (tier borders 40, 56, 80, 110, 140, 180, 240, 320, 400, 480).
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSBuildingGapPassClassTest, "RTSUnitTemplate.Characterization.BuildingGapPassClass", RTSCharacterization::TestFlags)

bool FRTSBuildingGapPassClassTest::RunTest(const FString& Parameters)
{
	IConsoleVariable* Enabled = IConsoleManager::Get().FindConsoleVariable(TEXT("RTS.Nav.BuildingGaps"));
	IConsoleVariable* Factor = IConsoleManager::Get().FindConsoleVariable(TEXT("RTS.Nav.GapPassFactor"));
	IConsoleVariable* FactorBox = IConsoleManager::Get().FindConsoleVariable(TEXT("RTS.Nav.GapPassFactorBox"));
	if (!TestNotNull(TEXT("RTS.Nav.BuildingGaps"), Enabled) || !TestNotNull(TEXT("RTS.Nav.GapPassFactor"), Factor)
		|| !TestNotNull(TEXT("RTS.Nav.GapPassFactorBox"), FactorBox))
	{
		return false;
	}
	// Pin the defaults for the run, restore afterwards (CVars outlive the test).
	const int32 OldEnabled = Enabled->GetInt();
	const float OldFactor = Factor->GetFloat();
	const float OldFactorBox = FactorBox->GetFloat();
	Enabled->Set(1, ECVF_SetByCode);
	Factor->Set(0.85f, ECVF_SetByCode);
	FactorBox->Set(1.0f, ECVF_SetByCode);

	TestEqual(TEXT("No width"), URTSBuildingGapSubsystem::GetPassClass(0.f), 0);
	TestEqual(TEXT("Capsule 20 (needs 34)"), URTSBuildingGapSubsystem::GetPassClass(20.f), 1);
	TestEqual(TEXT("Capsule 30 (needs 51)"), URTSBuildingGapSubsystem::GetPassClass(30.f), 2);
	TestEqual(TEXT("Capsule 140 (needs 238)"), URTSBuildingGapSubsystem::GetPassClass(140.f), 7);
	TestEqual(TEXT("Box 77 (needs 154)"), URTSBuildingGapSubsystem::GetPassClass(77.f, true), 6);
	TestEqual(TEXT("Box 70 (needs 140)"), URTSBuildingGapSubsystem::GetPassClass(70.f, true), 5);
	TestEqual(TEXT("Box 300 (needs 600)"), URTSBuildingGapSubsystem::GetPassClass(300.f, true), 10);

	Enabled->Set(0, ECVF_SetByCode);
	TestEqual(TEXT("Feature off"), URTSBuildingGapSubsystem::GetPassClass(140.f), 0);

	Enabled->Set(OldEnabled, ECVF_SetByCode);
	Factor->Set(OldFactor, ECVF_SetByCode);
	FactorBox->Set(OldFactorBox, ECVF_SetByCode);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Formation slot assignment (moved out of ACustomControllerBase into RTSAssignmentSolver on 22.12.2026).
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSAssignmentSolverTest, "RTSUnitTemplate.Characterization.AssignmentSolver", RTSCharacterization::TestFlags)

bool FRTSAssignmentSolverTest::RunTest(const FString& Parameters)
{
	// Classic 3x3 example: optimal total 5 (unit0->slot1, unit1->slot0, unit2->slot2).
	const TArray<TArray<float>> M = { { 4.f, 1.f, 3.f }, { 2.f, 0.f, 5.f }, { 3.f, 2.f, 2.f } };
	const TArray<int32> Optimal = RTSAssignmentSolver::SolveHungarian(M);
	TestEqual(TEXT("Hungarian size"), Optimal.Num(), 3);
	if (Optimal.Num() == 3)
	{
		TestEqual(TEXT("Hungarian unit0"), Optimal[0], 1);
		TestEqual(TEXT("Hungarian unit1"), Optimal[1], 0);
		TestEqual(TEXT("Hungarian unit2"), Optimal[2], 2);
	}

	// Greedy takes the cheapest free slot in unit order: unit0->1, unit1->0 (slot 1 taken), unit2->2.
	const TArray<int32> Greedy = RTSAssignmentSolver::SolveGreedy(M);
	TestEqual(TEXT("Greedy size"), Greedy.Num(), 3);
	if (Greedy.Num() == 3)
	{
		TestEqual(TEXT("Greedy unit0"), Greedy[0], 1);
		TestEqual(TEXT("Greedy unit1"), Greedy[1], 0);
		TestEqual(TEXT("Greedy unit2"), Greedy[2], 2);
	}

	// Greedy differs from optimal where order matters: unit0 grabs slot0 (cost 1), unit1 is left with slot1 (cost 9);
	// the optimal solution is unit0->slot1, unit1->slot0 (2 + 2).
	const TArray<TArray<float>> Trap = { { 1.f, 2.f }, { 2.f, 9.f } };
	const TArray<int32> TrapGreedy = RTSAssignmentSolver::SolveGreedy(Trap);
	const TArray<int32> TrapOptimal = RTSAssignmentSolver::SolveHungarian(Trap);
	TestTrue(TEXT("Trap greedy"), TrapGreedy.Num() == 2 && TrapGreedy[0] == 0 && TrapGreedy[1] == 1);
	TestTrue(TEXT("Trap optimal"), TrapOptimal.Num() == 2 && TrapOptimal[0] == 1 && TrapOptimal[1] == 0);

	// More units than slots: greedy keeps every index valid.
	const TArray<TArray<float>> Wide = { { 1.f }, { 1.f }, { 1.f } };
	const TArray<int32> WideGreedy = RTSAssignmentSolver::SolveGreedy(Wide);
	TestTrue(TEXT("More units than slots stays in range"), WideGreedy.Num() == 3 && WideGreedy[0] == 0 && WideGreedy[1] == 0 && WideGreedy[2] == 0);

	// Empty input.
	TestEqual(TEXT("Greedy empty"), RTSAssignmentSolver::SolveGreedy({}).Num(), 0);
	TestEqual(TEXT("Hungarian empty"), RTSAssignmentSolver::SolveHungarian({}).Num(), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
