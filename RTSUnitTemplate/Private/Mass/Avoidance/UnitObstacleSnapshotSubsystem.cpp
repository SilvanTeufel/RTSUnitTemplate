// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Mass/Avoidance/UnitObstacleSnapshotSubsystem.h"

#include "MassExecutionContext.h"
#include "MassNavigationSubsystem.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassNavigationFragments.h"
#include "Avoidance/MassAvoidanceFragments.h"
#include "Mass/UnitMassTag.h"
#include "HAL/IConsoleManager.h"

void UUnitObstacleSnapshotSubsystem::Rebuild(const FNavigationObstacleHashGrid2D& Grid)
{
	check(IsInGameThread());

	// FCell and FItem are plain value types, so these are straight container copies. The cost
	// scales with the number of registered obstacles, not with the number of avoidance queries,
	// and it buys back running the whole avoidance pass in parallel.
	Cells = Grid.GetCells();
	Items = Grid.GetItems();
	bBuilt = true;
}

void UUnitObstacleSnapshotSubsystem::ResetAgents()
{
	check(IsInGameThread());
	// Only clear the occupied mark instead of shrinking the array: after a few frames the size
	// settles at the peak, after that no more memory allocations occur.
	for (FUnitObstacleAgentSnapshot& Entry : Agents)
	{
		Entry.bOccupied = false;
	}
	bAgentsBuilt = true;
}

void UUnitObstacleSnapshotSubsystem::AddAgent(const FMassEntityHandle Entity, const FUnitObstacleAgentSnapshot& Data)
{
	check(IsInGameThread());
	if (Entity.Index < 0)
	{
		return;
	}
	if (!Agents.IsValidIndex(Entity.Index))
	{
		Agents.SetNum(Entity.Index + 1, EAllowShrinking::No);
	}
	FUnitObstacleAgentSnapshot& Target = Agents[Entity.Index];
	Target = Data;
	Target.SerialNumber = Entity.SerialNumber;
	Target.bOccupied = true;
}

UUnitObstacleSnapshotProcessor::UUnitObstacleSnapshotProcessor(): EntityQuery()
{
	// Same phase as the avoidance work it feeds.
	ProcessingPhase = EMassProcessingPhase::PrePhysics;
	bAutoRegisterWithProcessingPhases = true;

	// Must observe the grid AFTER the engine finished updating it and BEFORE anything in the
	// Avoidance group reads the snapshot.
	ExecutionOrder.ExecuteAfter.Add(FName("MassNavigationObstacleGridProcessor"));
	ExecutionOrder.ExecuteBefore.Add(FName("Avoidance"));

	// The whole point: the copy happens where the engine also mutates the grid.
	bRequiresGameThreadExecution = true;

	ExecutionFlags = static_cast<uint8>(EProcessorExecutionFlags::Standalone
		| EProcessorExecutionFlags::Server | EProcessorExecutionFlags::Client);
}

void UUnitObstacleSnapshotProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	ProcessorRequirements.AddSubsystemRequirement<UMassNavigationSubsystem>(EMassFragmentAccess::ReadOnly);
	ProcessorRequirements.AddSubsystemRequirement<UUnitObstacleSnapshotSubsystem>(EMassFragmentAccess::ReadWrite);

	// Collect neighbour data. Position and radius are mandatory - the avoidance code used to read both
	// without safeguard (GetFragmentDataChecked / GetFragmentData), so it already assumed their presence
	// anyway. The other three are optional, because the old code fetched them via
	// GetFragmentDataPtr and checked for nullptr.
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FAgentRadiusFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassAvoidanceColliderFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);

	EntityQuery.RegisterWithProcessor(*this);
}

void UUnitObstacleSnapshotProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	// See mass_scopes: makes this processor visible as column Exclusive/UUnitObstacleSnapshotProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UUnitObstacleSnapshotProcessor);

	const UMassNavigationSubsystem* NavSubsystem = Context.GetSubsystem<UMassNavigationSubsystem>();
	UUnitObstacleSnapshotSubsystem* Snapshot = Context.GetMutableSubsystem<UUnitObstacleSnapshotSubsystem>();
	if (!NavSubsystem || !Snapshot)
	{
		return;
	}

	Snapshot->Rebuild(NavSubsystem->GetObstacleGrid());

	// Second part: the neighbours' fragment data. See FUnitObstacleAgentSnapshot - without it
	// UUnitMovingAvoidanceProcessor would still have to build live EntityViews over FOREIGN entities
	// and therefore could not run in parallel.
	Snapshot->ResetAgents();
	// RTS.Avoid.UseBoxRadius (UnitMovingAvoidanceProcessor.cpp): vehicles are a pill of their box for the others.
	static IConsoleVariable* UseBoxRadiusVar = IConsoleManager::Get().FindConsoleVariable(TEXT("RTS.Avoid.UseBoxRadius"));
	const bool bUseBoxRadius = !UseBoxRadiusVar || UseBoxRadiusVar->GetInt() != 0;
	EntityQuery.ForEachEntityChunk(Context, [Snapshot, bUseBoxRadius](FMassExecutionContext& ChunkContext)
	{
		const int32 Count = ChunkContext.GetNumEntities();
		const TConstArrayView<FTransformFragment> TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
		const TConstArrayView<FAgentRadiusFragment> RadiusList = ChunkContext.GetFragmentView<FAgentRadiusFragment>();
		const TConstArrayView<FMassVelocityFragment> VelocityList = ChunkContext.GetFragmentView<FMassVelocityFragment>();
		const TConstArrayView<FMassMoveTargetFragment> MoveTargetList = ChunkContext.GetFragmentView<FMassMoveTargetFragment>();
		const TConstArrayView<FMassAvoidanceColliderFragment> ColliderList = ChunkContext.GetFragmentView<FMassAvoidanceColliderFragment>();
		const TConstArrayView<FMassAgentCharacteristicsFragment> CharList = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();

		// Optional fragments deliver an EMPTY view if the archetype does not have them.
		const bool bHasVelocity = VelocityList.Num() > 0;
		const bool bHasMoveTarget = MoveTargetList.Num() > 0;
		const bool bHasColliderFragment = ColliderList.Num() > 0;
		const bool bIdleChunk = ChunkContext.DoesArchetypeHaveTag<FMassStateIdleTag>();

		for (int32 i = 0; i < Count; ++i)
		{
			FUnitObstacleAgentSnapshot Data;

			const FTransform& Xf = TransformList[i].GetTransform();
			Data.Location = Xf.GetLocation();
			Data.Forward = Xf.GetRotation().GetForwardVector();
			Data.AgentRadius = RadiusList[i].Radius;
			Data.Velocity = bHasVelocity ? VelocityList[i].Value : FVector::ZeroVector;
			Data.PushWeight = CharList.Num() > 0 ? CharList[i].GetPushWeight() : 1.f;
			Data.bIsVehicle = Data.PushWeight >= RTSPushWeight::HeavyRatio;
			Data.bIdleState = bIdleChunk;

			// Exactly the meaning from the old code: bCanAvoid == "has a move target at
			// all", and without a move target the neighbour counts as movable.
			Data.bCanAvoid = bHasMoveTarget;
			Data.bIsMoving = bHasMoveTarget
				? (MoveTargetList[i].GetCurrentAction() == EMassMovementAction::Move)
				: true;

			if (bHasColliderFragment)
			{
				Data.bHasCollider = true;
				if (ColliderList[i].Type == EMassColliderType::Circle)
				{
					Data.ColliderType = 0;
					Data.ColliderRadius = ColliderList[i].GetCircleCollider().Radius;
				}
				else
				{
					const FMassPillCollider Pill = ColliderList[i].GetPillCollider();
					Data.ColliderType = 1;
					Data.ColliderRadius = Pill.Radius;
					Data.PillHalfLength = Pill.HalfLength;
				}

				// Vehicles with a tagged BoxCollision (19.12.2026, "vehicles do not take their size into account"): the
				// collider came from the capsule, which is much smaller than a tank - others avoided a small circle in
				// the middle of it. Now a pill along the long box axis: radius = half width, ends at the box ends.
				if (bUseBoxRadius && CharList.Num() > 0 && CharList[i].bUseBoxComponent)
				{
					const float Ex = CharList[i].BoxExtent.X;
					const float Ey = CharList[i].BoxExtent.Y;
					if (Ex > KINDA_SMALL_NUMBER && Ey > KINDA_SMALL_NUMBER)
					{
						const float HalfWidth = FMath::Min(Ex, Ey);
						const float HalfLength = FMath::Abs(Ex - Ey);
						if (Ey > Ex)
						{
							// Long axis is the actor's right vector; Forward is only used to lay out the pill.
							Data.Forward = Xf.GetRotation().GetRightVector();
						}
						Data.ColliderRadius = FMath::Max(Data.ColliderRadius, HalfWidth);
						Data.PillHalfLength = HalfLength;
						Data.ColliderType = HalfLength > 1.f ? 1 : 0;
						Data.AgentRadius = FMath::Max(Data.AgentRadius, FMath::Max(Ex, Ey));
						Data.bIsVehicle = true;
					}
				}
			}

			Snapshot->AddAgent(ChunkContext.GetEntity(i), Data);
		}
	});
}
