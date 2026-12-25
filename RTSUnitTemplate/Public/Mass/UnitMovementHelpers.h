// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// Part 5/10 of UnitMassTag.h (split 22.12.2026, content unchanged): inline movement helpers (move target, stop, worker stop prediction, patrol targets).
// Include "Mass/UnitMassTag.h" to get everything; the parts include each other in their original order.

#include "Mass/UnitAIFragments.h"

inline void UpdateMoveTarget(FMassMoveTargetFragment& MoveTarget, const FVector& TargetLocation, float Speed, UWorld* World)
{
	if (!World)
	{
		// Log the error and exit
		//UE_LOG(LogRTSMass, Error, TEXT("UChaseStateProcessor::UpdateMoveTarget: World is null! Cannot update MoveTarget."));
		return;
	}

	ensureMsgf(World->GetNetMode() != NM_Client, TEXT("UpdateMoveTarget should only be called on the authority (File: %s, Line: %d)"), TEXT(__FILE__), __LINE__);

	// DIAGNOSTICS (19.08.): who sets a march target outside the navigation mesh?
	//
	// This function is the funnel - all state processors issue their march orders here.
	// Instead of guessing at fourteen write sites of StoredLocation (three attempts, three corrections),
	// the caller reports itself here. Measured: units in state Run march to points
	// at (2956..4328, -13710..-14960), 1700-2900 outside the NavMeshBoundsVolume; every path query
	// there fails and is repeated until the end of the game.
	//
	// Only the first three cases per world, otherwise the log fills up. The counter hangs on the world
	// (GetTimeSeconds-free world state would be more effort; a static would be cumulative over PIE sessions
	// and therefore worthless - see the trap in static-vs-world-time-latch).
	{
		static thread_local const UWorld* LastWorld = nullptr;
		static thread_local int32 ReportedInWorld = 0;
		if (LastWorld != World)
		{
			LastWorld = World;
			ReportedInWorld = 0;
		}
		if (ReportedInWorld < 3)
		{
			if (UNavigationSystemV1* DiagNav = UNavigationSystemV1::GetCurrent(World))
			{
				FNavLocation DiagProj;
				if (!DiagNav->ProjectPointToNavigation(TargetLocation, DiagProj, FVector(500.f, 500.f, 1000.f)))
				{
					++ReportedInWorld;
					FDebug::DumpStackTraceToLog(TEXT("[MarschAusserhalb] Aufrufer:"), ELogVerbosity::Warning);
				}
			}
		}
	}
    
	// --- Modify the Fragment ---
	MoveTarget.CreateNewAction(EMassMovementAction::Move, *World); // Important: create the action anew!
	
	// FIX: Calculate direction BEFORE updating the Center
	FVector Direction = (TargetLocation - MoveTarget.Center);
	if (!Direction.IsNearlyZero())
	{
		MoveTarget.Forward = Direction.GetSafeNormal();
	}

	MoveTarget.Center = TargetLocation;
	MoveTarget.DesiredSpeed.Set(Speed);
	MoveTarget.IntentAtGoal = EMassMovementAction::Stand; // Stop when the target is reached (or whatever is desired)
	//MoveTarget.SlackRadius = 50.f; // Standard acceptance radius for movement (adjust if needed)
}


inline void StopMovement(FMassMoveTargetFragment& MoveTarget, UWorld* World)
{
	// Safety check for the world pointer
	if (!World)
	{
		return;
	}

	ensureMsgf(World->GetNetMode() != NM_Client, TEXT("StopMovement should only be called on the authority"));

	// Modify the passed-in fragment directly
	MoveTarget.CreateNewAction(EMassMovementAction::Stand, *World); // Important: create the action anew!
	MoveTarget.DesiredSpeed.Set(0.f);
	// Other fields like Center, SlackRadius etc. stay unchanged but are irrelevant for standing.
}

// CLIENT-ONLY worker movement prediction (mirrors the proven Chase/Run prediction pattern).
// Workers are server-AI-driven: on the client the destination is known ONLY through the
// *replicated* FMassMoveTargetFragment (Center/DesiredSpeed), never through
// FMassWorkerStatsFragment (which is NOT replicated). For Base/Build/Resource the replicated
// Center is the node center, while the server halts `ArrivalDistance` short of it
// (ArrivalDistanceMultiplier * MovementAcceptanceRadius). We therefore predict a stop point
// that far short of Center so the client anticipates the server's stop instead of running all
// the way to the node and snapping back when the stop replicates.
//
// This writes ONLY the prediction fragment. It never touches the authoritative MoveTarget and
// never authors a state tag on the client (client-side worker tag authoring is what caused the
// documented per-cycle GetUnitState flip / broken animation, so it is deliberately avoided).
inline void PredictWorkerStop(
	FMassClientPredictionFragment& Pred,
	const FVector& CurrentLocation,
	const FVector& TargetCenter,
	float ReplicatedSpeed,
	float ArrivalDistance,
	float AcceptanceRadius = 50.f)
{
	FVector ToCenter = TargetCenter - CurrentLocation;
	ToCenter.Z = 0.f;
	const float Dist2D = ToCenter.Size2D();
	const float Arrival = FMath::Max(0.f, ArrivalDistance);

	if (ReplicatedSpeed > KINDA_SMALL_NUMBER && Dist2D > Arrival + KINDA_SMALL_NUMBER)
	{
		// Aim at the point ArrivalDistance short of the node center. Anchored to the replicated
		// Center, so it stays a stable world point as we approach (no run-away with local motion).
		const FVector Dir = ToCenter / Dist2D;
		Pred.Location = TargetCenter - Dir * Arrival;
		Pred.PredDesiredSpeed = ReplicatedSpeed;
	}
	else
	{
		// Inside the arrival band, or the server has already stopped moving: hold locally so the
		// local mover does not creep toward the node ahead of the next replication.
		Pred.Location = CurrentLocation;
		Pred.PredDesiredSpeed = 0.f;
	}
	Pred.PredAcceptanceRadius = FMath::Max(1.f, AcceptanceRadius);
	Pred.bHasData = true;
	Pred.PredSource = 1; // [PredDiag]
}

/**
 * A unit's "home" while it belongs to a waypoint: a fixed point scattered inside
 * Radius around the waypoint, unique per entity.
 *
 * Every return-to-post path in the state machine targets FMassAIStateFragment::StoredLocation.
 * Storing the bare waypoint made all units pile up on the exact same spot, and computing a
 * fresh random point each time made client and server disagree about where the unit belongs,
 * which showed up as jitter. This is derived from the entity index only, so it is stable over
 * time AND identical on both sides. Golden-angle distribution with a sqrt radius, so points
 * spread evenly over the disc instead of bunching in the middle (same idea as
 * CalculateChaseOffset in ChaseStateProcessor).
 */
inline FVector GetPatrolHomeLocation(const FMassEntityHandle& Entity, const FVector& WaypointLocation, float Radius, UWorld* World = nullptr)
{
	if (!Entity.IsSet() || Radius <= KINDA_SMALL_NUMBER)
	{
		return WaypointLocation;
	}

	const float Index = static_cast<float>(Entity.Index);
	const float AngleRad = FMath::DegreesToRadians(FMath::Fmod(Index * 137.50776405f, 360.0f));
	const float R = Radius * FMath::Sqrt(FMath::Frac(Index * 0.61803398875f));

	const FVector Scattered = WaypointLocation + FVector(R * FMath::Cos(AngleRad), R * FMath::Sin(AngleRad), 0.0f);

	// Pull onto the navigation mesh if a world is known.
	//
	// The scattered point was pure computation: if the waypoint is near the map edge, the
	// home point lands OUTSIDE the NavMeshBoundsVolume. Every way back to the post then targets a
	// point to which there is no path - the search fails (valid path object, zero points) and
	// is repeated every tick until the game ends. Measured on 19.08.: in 6 of 9 samples the
	// rejected target point was EXACTLY this home point, for both factions.
	//
	// The projection is deterministic, so the promise in the comment above holds:
	// stable over time AND identical on client and server. If it fails, the
	// scattered point stays - then nothing is gained, but nothing lost either.
	if (World)
	{
		if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World))
		{
			FNavLocation ProjectedPoint;
			if (NavSys->ProjectPointToNavigation(Scattered, ProjectedPoint, FVector(Radius, Radius, 1000.f)))
			{
				return ProjectedPoint.Location;
			}
		}
	}

	return Scattered;
}

inline void SetNewRandomPatrolTarget(FMassPatrolFragment& PatrolFrag, FMassMoveTargetFragment& MoveTarget, FMassAIStateFragment* StateFragPtr, UNavigationSystemV1* NavSys, UWorld* World, float Speed, const FMassEntityHandle& Entity = FMassEntityHandle())
{
	FVector BaseWaypointLocation = PatrolFrag.TargetWaypointLocation; // Must be set correctly!
	if (BaseWaypointLocation == FVector::ZeroVector)
	{
		// Fallback or error handling when no base position is known
		MoveTarget.CreateNewAction(EMassMovementAction::Stand, *World); // Stop
		MoveTarget.DesiredSpeed.Set(0.f);
		return;
	}

	FNavLocation RandomPoint;
	bool bSuccess = false;
	int Attempts = 0;
	constexpr int MaxAttempts = 5;

	while (!bSuccess && Attempts < MaxAttempts)
	{
		// Find a random point within the radius around the base waypoint
		bSuccess = NavSys->GetRandomReachablePointInRadius(BaseWaypointLocation, PatrolFrag.RandomPatrolRadius, RandomPoint);
		Attempts++;
	}

	if (bSuccess)
	{
		StateFragPtr->StoredLocation = RandomPoint.Location;
		UpdateMoveTarget(MoveTarget, RandomPoint.Location, Speed, World);
	}
	else
	{
		// The navmesh query can fail for a perfectly good waypoint - a small
		// RandomPatrolRadius, a waypoint sitting slightly off the navmesh, or a flying
		// unit above it are enough. Doing nothing here left the unit with NO move target
		// and StoredLocation still on its spawn point, so it never travelled and every
		// return-to-post path dragged it back to where it started. Fall back to the unit's
		// own home slot so a failing navmesh does not pile everyone onto the waypoint.
		const FVector Fallback = GetPatrolHomeLocation(Entity, BaseWaypointLocation, PatrolFrag.RandomPatrolRadius);
		StateFragPtr->StoredLocation = Fallback;
		UpdateMoveTarget(MoveTarget, Fallback, Speed, World);
	}
}
