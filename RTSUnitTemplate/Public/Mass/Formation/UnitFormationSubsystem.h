// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "MassProcessor.h"
#include "MassEntityTypes.h"
#include "MassEntityQuery.h"
#include "Mass/ExternalSubsystemTraits.h"
#include "UnitFormationSubsystem.generated.h"

/**
 * Formation keeping while marching (AoE4 style), driven ONLY through speed.
 *
 * Idea: every unit keeps walking its own path to its own formation target - that already
 * holds the formation together sideways largely. The block only stretches apart in
 * marching direction (different speeds, detours around obstacles). Exactly that is regulated here:
 *
 *   Target slot  = group centroid + formation offset (target - target centroid)
 *   Lengthwise error = distance to the target slot along the marching direction (positive = behind)
 *   Speed        = group speed (slowest) * clamp(1 + error/correction distance, MinSlow, MaxBoost)
 *
 * MoveTarget.Center is NEVER touched. A shifted target triggers a new path search in the
 * UnitMovementProcessor, and during it the unit stands (DesiredVelocity = 0) - that was the
 * fundamental flaw of the customer approach in TemplateLab, which resent slot targets 1-2x per second.
 *
 * Flow per frame:
 *   1. ExecuteBatchMove (game thread) creates groups -> queue (critical section),
 *      because the order can run concurrently with the Mass phases.
 *   2. UUnitFormationGatherProcessor (serial, GameThread): work in the queue,
 *      sum up centroid/speed per group, check lateral steering against the navmesh.
 *   3. UUnitFormationSteerProcessor (ParallelForEachEntityChunk): reads its own fragments plus the
 *      group table finished in step 2 and scales Steering.DesiredVelocity.
 * No foreign entity accesses in the parallel loop -> no CurrentArchetype race.
 */

/** Marks a unit that is currently marching as part of a formation group. */
USTRUCT()
struct RTSUNITTEMPLATE_API FUnitFormationMemberTag : public FMassTag
{
	GENERATED_BODY()
};

/** Per-entity membership, indexed by FMassEntityHandle::Index (same idea as the obstacle snapshot). */
struct FUnitFormationMember
{
	/** Formation offset relative to the group's target centroid (2D, world space). */
	FVector2f Offset = FVector2f::ZeroVector;

	/** Smoothed speed factor; written only by the steer pass for its own entity. */
	float SmoothedFactor = 1.f;

	int32 SerialNumber = 0;
	int32 GroupId = INDEX_NONE;

	/** Lateral steering toward the slot would leave the navmesh (navmesh raycast in the gather pass). */
	bool bLateralBlocked = false;
};

/** Per-group state. Accumulators are filled by the gather pass, the rest is read by the steer pass. */
struct FUnitFormationGroup
{
	/** Centroid of all member targets - the formation's "anchor" at the destination. */
	FVector2f TargetCentroid = FVector2f::ZeroVector;

	/** Largest |Offset| of the group; used to size the final approach phase. */
	float Radius = 0.f;

	// --- Result of the last gather pass (read-only for the steer pass) ---
	FVector2f Centroid = FVector2f::ZeroVector;
	FVector2f Heading = FVector2f(1.f, 0.f);
	float MinSpeed = 0.f;
	int32 ActiveCount = 0;
	bool bHasCentroid = false;
	/** True once the block is close to its destination - regulation then only boosts, never slows. */
	bool bFinalPhase = false;

	/**
	 * Mean (target factor - 1) over the members, subtracted again in the steer pass. The square-root
	 * response is not symmetric over a real distribution of errors; without this the whole block
	 * marched up to 15 % below its pace (measured: avg velocity 680 at group speed 800).
	 */
	float FactorBias = 0.f;

	/**
	 * Consecutive gather passes with fewer than two members. A new group is only removed after a
	 * grace period: the member tag is added deferred, so the first passes can see no member at all.
	 */
	int32 EmptyPasses = 0;

};

/** One queued membership change, produced on the game thread by a move command. */
struct FUnitFormationRequest
{
	FMassEntityHandle Entity;
	FVector2f Offset = FVector2f::ZeroVector;
	/** INDEX_NONE = remove the entity from any formation. */
	int32 GroupId = INDEX_NONE;
};

UCLASS()
class RTSUNITTEMPLATE_API UUnitFormationSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/**
	 * Registers a new formation group for a move command. Game thread.
	 * @param Entities  units that received the move order
	 * @param Targets   their final (already nav-validated) destinations, same order
	 * @return the new group id, or INDEX_NONE if the group was too small / the feature is off
	 */
	int32 RegisterGroup(const TArray<FMassEntityHandle>& Entities, const TArray<FVector>& Targets);

	/** Removes the entities from any formation group. Game thread. */
	void UnregisterEntities(const TArray<FMassEntityHandle>& Entities);

	/** True when the feature is switched on (rts.formation.enable). */
	static bool IsFormationEnabled();

	/** Minimum number of units for a move order to form a group (rts.formation.mingroupsize). */
	static int32 GetMinGroupSize();

	// --- Used by the processors only ---

	/** Applies all queued requests. Called by the gather pass before it reads anything. */
	void ConsumePendingRequests();

	FORCEINLINE const FUnitFormationMember* FindMember(const FMassEntityHandle Entity) const
	{
		if (!Members.IsValidIndex(Entity.Index))
		{
			return nullptr;
		}
		const FUnitFormationMember& Entry = Members[Entity.Index];
		return (Entry.GroupId != INDEX_NONE && Entry.SerialNumber == Entity.SerialNumber) ? &Entry : nullptr;
	}

	/** Mutable variant for the steer pass. Each chunk only touches its own entities' entries. */
	FORCEINLINE FUnitFormationMember* FindMemberMutable(const FMassEntityHandle Entity)
	{
		return const_cast<FUnitFormationMember*>(FindMember(Entity));
	}

	void RemoveMember(const FMassEntityHandle Entity);

	FORCEINLINE const FUnitFormationGroup* FindGroup(const int32 GroupId) const { return Groups.Find(GroupId); }
	FORCEINLINE FUnitFormationGroup* FindGroupMutable(const int32 GroupId) { return Groups.Find(GroupId); }
	TMap<int32, FUnitFormationGroup>& GetGroupsMutable() { return Groups; }
	const TMap<int32, FUnitFormationGroup>& GetGroups() const { return Groups; }

private:
	/** Indexed by FMassEntityHandle::Index. Only resized inside ConsumePendingRequests. */
	TArray<FUnitFormationMember> Members;
	TMap<int32, FUnitFormationGroup> Groups;

	/** Group data waiting for the next gather pass (written on the game thread). */
	TMap<int32, FUnitFormationGroup> PendingGroups;
	TArray<FUnitFormationRequest> PendingRequests;
	FCriticalSection PendingLock;

	int32 NextGroupId = 0;
};

/**
 * Data access is synchronised by the processor order (gather -> steer) and the pending-request
 * lock, so Mass may run both processors off the game thread.
 */
template<>
struct TMassExternalSubsystemTraits<UUnitFormationSubsystem> final
{
	enum
	{
		GameThreadOnly = false,
		ThreadSafeWrite = false,
	};
};

/**
 * Pass 1: applies queued membership changes and builds the per-group centroid / heading / pace.
 * Serial, but not bound to the game thread - it reads only the entities' own fragments.
 */
UCLASS()
class RTSUNITTEMPLATE_API UUnitFormationGatherProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UUnitFormationGatherProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

private:
	FMassEntityQuery EntityQuery;

	/** Pass counter for spreading the navmesh checks over several frames. */
	uint32 NavCheckPass = 0;
};

/**
 * Pass 2: scales Steering.DesiredVelocity per unit so the block keeps its shape along the march
 * direction. Runs in parallel over chunks.
 */
UCLASS()
class RTSUNITTEMPLATE_API UUnitFormationSteerProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UUnitFormationSteerProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

private:
	FMassEntityQuery EntityQuery;
};
