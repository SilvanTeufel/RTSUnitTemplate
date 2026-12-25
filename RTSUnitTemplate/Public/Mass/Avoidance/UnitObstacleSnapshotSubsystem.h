// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "MassProcessor.h"
// Declares FNavigationObstacleHashGrid2D (typedef of THierarchicalHashGrid2D) and its FCell/FItem.
#include "MassNavigationSubsystem.h"
#include "UnitObstacleSnapshotSubsystem.generated.h"

/**
 * Immutable per-frame copy of UMassNavigationSubsystem's avoidance obstacle grid.
 *
 * Why this exists: UUnitMovingAvoidanceProcessor wants to run off the game thread, but the
 * engine grid is a TSet<FCell> + TSparseArray<FItem> that keeps being mutated while we read
 * it - UMassNavigationObstacleRemoverProcessor is a UMassObserverProcessor, so it fires on
 * entity destruction outside the phase dependency graph and no ExecuteAfter can order us
 * against it. Reading it concurrently crashed in TSparseArray::IsValidIndex(), which indexes
 * the allocation bit array and asserts ("Index>=0 && Index<NumBits") instead of returning
 * false, so the defensive check in FindCloseObstacles could never help.
 *
 * UUnitObstacleSnapshotProcessor rebuilds this copy once per frame ON THE GAME THREAD, where
 * it cannot overlap with those mutations. Everything that reads it afterwards is read-only and
 * therefore safe from any thread.
 *
 * Only the mutable parts are copied. Cell size / level configuration is set up once at grid
 * construction and never changes, so the avoidance code keeps reading that straight off the
 * live grid for the query-bounds math.
 */
/**
  * Everything the avoidance logic reads from a NEIGHBOUR - as a pure value type.
  *
  * WHAT FOR: UUnitMovingAvoidanceProcessor read this data per neighbour and per frame directly from
  * its fragments (FMassEntityView / GetFragmentDataChecked). These are foreign entity accesses,
  * and exactly they are why the processor is pinned to the game thread: a
  * parallel run provoked the CurrentArchetype race, because GetFragmentDataPtr touches the
  * archetype of the OTHER entity while another thread may move it.
  *
  * With this table the AvoidanceLoop only reads (a) the fragments of its own chunk and
  * (b) an immutable copy. That is the criterion for ParallelForEachEntityChunk.
  *
  * The grid alone was not enough for that: it only delivers WHICH entity is nearby, not
  * its position, velocity or extent.
  */
struct FUnitObstacleAgentSnapshot
{
	FVector Location = FVector::ZeroVector;
	FVector Forward = FVector::ForwardVector;
	FVector Velocity = FVector::ZeroVector;

	float AgentRadius = 0.f;
	float ColliderRadius = 0.f;
	float PillHalfLength = 0.f;

	/** FMassAgentCharacteristicsFragment::GetPushWeight (1 without the fragment). */
	float PushWeight = 1.f;

	/** Validity mark: replaces EntityManager.IsEntityValid without touching the EntityManager. */
	int32 SerialNumber = 0;

	/** 0 = circle, 1 = pill. uint8 instead of EMassColliderType so the header stays light. */
	uint8 ColliderType = 0;

	bool bOccupied = false;
	bool bHasCollider = false;
	bool bCanAvoid = false;
	bool bIsMoving = true;
	/** Has a tagged BoxCollision (vehicle): others steer around it with the clearance steering (RTS.Avoid.ClearanceGain). */
	bool bIsVehicle = false;
	/** In the Idle state: was in the obstacle grid before 19.12.2026 (UDynamicObstacleRegProcessor::MovingObstacleQuery). */
	bool bIdleState = false;
};

UCLASS()
class RTSUNITTEMPLATE_API UUnitObstacleSnapshotSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Copy the grid's mutable state. Game thread only. */
	void Rebuild(const FNavigationObstacleHashGrid2D& Grid);

	/** Empty the neighbour data table. Game thread. */
	void ResetAgents();

	/** Enter a neighbour. Game thread, during the snapshot. */
	void AddAgent(const FMassEntityHandle Entity, const FUnitObstacleAgentSnapshot& Data);

	/**
	  * Look up neighbour data. Safe from ANY thread once the snapshot is in place.
	  * Returns nullptr if the entity did not exist at snapshot time - the caller
	  * treats that like the formerly preceding IsEntityValid == false.
	  */
	FORCEINLINE const FUnitObstacleAgentSnapshot* FindAgent(const FMassEntityHandle Entity) const
	{
		if (!Agents.IsValidIndex(Entity.Index))
		{
			return nullptr;
		}
		const FUnitObstacleAgentSnapshot& Entry = Agents[Entity.Index];
		// The serial number comparison catches the case that the index was given to
		// a DIFFERENT entity since the snapshot. Without it a neighbour would avoid with the data of a
		// long destroyed predecessor.
		return (Entry.bOccupied && Entry.SerialNumber == Entity.SerialNumber) ? &Entry : nullptr;
	}

	/** False as long as the table has never been filled. */
	FORCEINLINE bool HasAgentTable() const { return bAgentsBuilt; }

	/** Cell lookup against the snapshot, mirroring FHierarchicalHashGrid2D::FindCell. */
	FORCEINLINE const FNavigationObstacleHashGrid2D::FCell* FindCell(const int32 X, const int32 Y, const int32 Level) const
	{
		return Cells.Find(FNavigationObstacleHashGrid2D::FCell(X, Y, Level));
	}

	FORCEINLINE const TSparseArray<FNavigationObstacleHashGrid2D::FItem>& GetItems() const { return Items; }

	/** False until the first Rebuild; callers must fall back to doing nothing, never to the live grid. */
	FORCEINLINE bool IsValidSnapshot() const { return bBuilt; }

private:
	TSet<FNavigationObstacleHashGrid2D::FCell> Cells;
	TSparseArray<FNavigationObstacleHashGrid2D::FItem> Items;
	bool bBuilt = false;

	/**
	  * Indexed via FMassEntityHandle::Index instead of as a TMap: one array access instead of a
	  * hash lookup. The loop looks up up to MaxObstacleResults neighbours per unit and frame
	  * - with 510 units that is tens of thousands of accesses, there the difference counts.
	  */
	TArray<FUnitObstacleAgentSnapshot> Agents;
	bool bAgentsBuilt = false;
};

/**
 * Rebuilds UUnitObstacleSnapshotSubsystem once per frame, on the game thread, after the engine
 * has finished updating the obstacle grid and before the Avoidance group consumes it.
 */
UCLASS()
class RTSUNITTEMPLATE_API UUnitObstacleSnapshotProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UUnitObstacleSnapshotProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

private:
	FMassEntityQuery EntityQuery;
};
