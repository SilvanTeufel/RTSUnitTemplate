// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "MassEntityTypes.h"
#include "NavigationPath.h" // Required for FNavPathSharedPtr
#include "Mass/MassFragmentTraitsOverrides.h"
#include "UnitNavigationFragments.generated.h" // Needs USTRUCT for reflection

USTRUCT()
struct FUnitNavigationPathFragment : public FMassFragment
{
	GENERATED_BODY()

	/** The calculated path the entity is currently following. */
	FNavPathSharedPtr CurrentPath;

	/** The index of the next path point in CurrentPath->GetPathPoints() the entity should move towards. */
	UPROPERTY(Transient) // Transient as path points are runtime data and path object itself isn't UPROPERTY
	int32 CurrentPathPointIndex = 0;

	/** The final destination the path was generated for (useful for checking if target changed). */
	UPROPERTY() // UPROPERTY needed for tracking changes/replication if necessary later
	FVector PathTargetLocation = FVector::ZeroVector;

	UPROPERTY() 
	bool bIsPathfindingInProgress = false;

	/**
	 * World time from which a path search may be started again for this entity.
	 *
	 * Background (19.08.): if the TARGET cannot be projected onto the navigation mesh, FindPathSync
	 * fails with a valid path object and ZERO points. The callback takes nothing over,
	 * the unit stays without a path - and on the next tick the same request goes out again. Two
	 * unreachable expansion markers in the test level cost ~28500 requests per match this way, while the
	 * affected workers stood still at full desired speed.
	 *
	 * Deliberately a TEMPORAL lock and not a permanent one: the mesh changes when buildings fall
	 * or an energy wall disappears - a once unreachable target can become reachable later.
	 * World time and not `static`, so the lock applies per world and does not survive a PIE switch.
	 */
	UPROPERTY()
	float EarliestNextSearch = 0.f;

	/** Seconds the movement step has been clamped at a navmesh edge in a row (UUnitApplyMassMovementProcessor). */
	float NavClampSeconds = 0.f;

	/**
	 * The current path was dropped automatically (navmesh edge clamp), not by a new order. The next search then
	 * must not shorten the order's goal (MoveTarget.Center) to the end of a partial path.
	 */
	bool bAutoRepath = false;

	/**
	 * The current path came from such an automatic search: advance waypoints only when the current one is reached
	 * or passed, never by skipping ahead to a nearer segment (that skip pointed the unit across the edge before).
	 */
	bool bStrictAdvance = false;

	/** Fresh path searches the RunStall watchdog already tried before giving up to Idle (reset on progress). */
	uint8 StallRepathCount = 0;

	/** Client: seconds the unit has been far from the (extrapolated) server position while both move. */
	float RouteMismatchSeconds = 0.f;

	/** Reset path data */
	void ResetPath()
	{
		CurrentPath.Reset(); // Clears the shared pointer
		CurrentPathPointIndex = 0;
		PathTargetLocation = FVector::ZeroVector;
	}

	bool HasValidPath() const
	{
		return CurrentPath.IsValid();
	}
};