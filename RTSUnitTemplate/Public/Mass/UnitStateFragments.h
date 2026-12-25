// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// Part 2/10 of UnitMassTag.h (split 22.12.2026, content unchanged): client prediction, charge, transport, gameplay effect, worker and unit-state fragments.
// Include "Mass/UnitMassTag.h" to get everything; the parts include each other in their original order.

#include "Mass/UnitTags.h"
#include "UnitStateFragments.generated.h"

// Client-side prediction fragment to carry desired speed and acceptance radius without touching authoritative MoveTarget
USTRUCT()
struct FMassClientPredictionFragment : public FMassFragment
{
	GENERATED_BODY()

	// Predicted desired speed to use on client while FMassClientPredictedMoveTag is present
	UPROPERTY()
	float PredDesiredSpeed = 0.f;

	// Predicted acceptance radius for steering/path arrival checks
	UPROPERTY()
	float PredAcceptanceRadius = 50.f;

	// Whether the values above are initialized for this prediction
	UPROPERTY()
	bool bHasData = false;

	// WHERE this prediction comes from - pure diagnostics.
	//
	// There are twenty places that arm bHasData. Which of them holds a given unit
	// cannot be read from the result, and guessing led in the wrong direction several times
	// on 14.09.2026. The number is set at every write site and printed by
	// [PatrolDiag]; the mapping is in the legend there.
	UPROPERTY()
	uint8 PredSource = 0;

	UPROPERTY()
	FVector Location = FVector::ZeroVector;


	// World time (seconds) when the player last issued a client-predicted MOVE command for this unit.
	// Used as a bounded grace window so a freshly predicted Run can beat stale replicated worker bits
	// without permanently suppressing a *later* genuine server worker command. <0 = none.
	UPROPERTY()
	float CommandPredictTime = -1000.f;

	// Consecutive reconcile ticks the server unit has appeared blocked/settled (authoritative position
	// barely advancing despite DesiredSpeed>0). Used by ClientReplicationProcessor to require SUSTAINED
	// blocking before treating a unit as arrived — so a brief slowdown while turning a sharp corner is
	// not mistaken for a clump block (which would re-anchor the target + damp -> a corner stall).
	UPROPERTY()
	int32 ServerBlockedStreak = 0;

	/**
	 * How many reconcile ticks in a row the AUTHORITATIVE position has not moved at all.
	 *
	 * Deliberately counted WITHOUT the fresh-data guard, unlike ServerBlockedStreak. The guard
	 * requires a server movement over 1 cm for a tick to count at all - but a unit standing on the
	 * server moves exactly 0.00 and thereby locks itself out.
	 * Exactly this unit is meant to be captured here.
	 *
	 * The ambiguity (no data arrived vs. server really standing) is irrelevant for the
	 * only consumer - the distance brake in the client mover: if the client is visibly running
	 * ahead of a position that has not moved for half a second,
	 * continuing to run is wrong in BOTH readings.
	 */
	int32 AuthStillStreak = 0;

	/**
	 * The hold while the server is standing is LATCHED.
	 *
	 * ADDENDUM 16.09.2026, third attempt at the same bug. v2 pushed the distance from 130 to 25
	 * - and there it oscillated again, this time around the tolerance of 25:
	 *   Abstand=25.5 ... 25.0 ... 25.8 ... 25.0
	 * The cause is the same as with v1, just one level deeper: the hold CHECKED the distance
	 * that it influences itself. Above the tolerance it holds, the reconciler pulls below it, it
	 * releases, the mover pushes above it again.
	 *
	 * That also explains the back-and-forth turning: the unit orients itself by its
	 * travel direction, and that reverses every cycle.
	 *
	 * Therefore the hold is now latched. SWITCHING ON may still check the distance - that
	 * happens once. SWITCHING OFF depends exclusively on whether the authoritative position
	 * MOVES again (AuthStillStreak == 0), i.e. on a quantity the hold does not influence.
	 * A control loop can only oscillate if its switch-off condition depends on its own effect -
	 * exactly that is no longer the case here.
	 */
	bool bAuthStillHalt = false;

	// Eased 0..1 weight for context-aware reconciliation softening (#2b): rises toward 1 while the unit
	// is in a tight/dense spot (FMassSoftAvoidanceTag present), falls toward 0 otherwise. Smoothly faded
	// (FInterpTo) so the per-tick toggling of the tag does not cause Kp flicker.
	UPROPERTY()
	float CornerSoftenWeight = 0.f;
};

USTRUCT()
struct FMassChargeTimerFragment : public FMassFragment
{
	GENERATED_BODY()

	// Time when the charge effect should end (using game time seconds)
	UPROPERTY()
	float ChargeEndTime = 0.f;

	// The speed the unit should revert to after the charge
	UPROPERTY()
	float OriginalDesiredSpeed = 0.f; // Or just float if you don't use FMassFactor for speed

	// Flag to indicate if the original speed was set (optional, for robustness)
	UPROPERTY()
	bool bOriginalSpeedSet = false;
};

USTRUCT()
struct FMassTransportFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Transport")
	float InstantLoadRange = 300.f;

	UPROPERTY(EditAnywhere, Category = "Transport")
	int32 TransportId = 0;

	UPROPERTY(EditAnywhere, Category = "Transport")
	float DeactivationTimer = 0.f;
};

USTRUCT()
struct FMassMovementOverrideFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Movement")
	bool bOverrideMaxSpeed = false;

	UPROPERTY(EditAnywhere, Category = "Movement")
	float OverriddenMaxSpeed = 0.f;

	// You could add bOverrideAcceleration, OverriddenAcceleration, etc.
};


USTRUCT()
struct FMassGameplayEffectFragment : public FMassFragment
{
	GENERATED_BODY()
	
	UPROPERTY(EditAnywhere, Category = "Ability")
	TSubclassOf<UGameplayEffect> FriendlyEffect;

	UPROPERTY(EditAnywhere, Category = "Ability")
	TSubclassOf<UGameplayEffect> EnemyEffect;

	UPROPERTY(EditAnywhere, Category = "Ability")
	float EffectRadius = 0.f;

	/** False: units with FMassAgentCharacteristicsFragment::bIsFlying get neither effect (UAreaDecalComponent::bAffectFlyingUnits). */
	UPROPERTY(EditAnywhere, Category = "Ability")
	bool bAffectFlyingUnits = true;
};

USTRUCT()
struct FMassBeaconFragment : public FMassFragment
{
	GENERATED_BODY()
	
	UPROPERTY()
	float BeaconRange = 0.f;
};

USTRUCT()
struct FMassGameplayEffectTargetFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Ability")
	bool FriendlyEffectApplied = false;

	UPROPERTY(EditAnywhere, Category = "Ability")
	bool EnemyEffectApplied = false;
	
	UPROPERTY(EditAnywhere, Category = "Ability")
	float LastFriendlyEffectTime = 0.f;

	UPROPERTY(EditAnywhere, Category = "Ability")
	float LastEnemyEffectTime = 0.f;
	
	UPROPERTY(EditAnywhere, Category = "Ability")
	float FriendlyEffectCoolDown = 20.f;
	
	UPROPERTY(EditAnywhere, Category = "Ability")
	float EnemyEffectCoolDown = 20.f;
};

USTRUCT()
struct FMassWorkerStatsFragment : public FMassFragment
{
	GENERATED_BODY()

	/** Time in seconds it takes this worker to extract one 'unit' of resource. */
	UPROPERTY(EditAnywhere, Category = "Worker")
	float ResourceExtractionTime = 2.0f;

	/**
	 * Distance to the repair target, IN ADDITION to the two capsule radii.
	 *
	 * Filled from AWorkingUnitBase::RepairDistance. What matters is that approach AND
	 * repair use the same value: before, the approach computed with FollowRadius and the
	 * repair with RepairDistance. If FollowRadius was small, the worker had to get unrealistically
	 * close to even switch into the repair state - and often never got there due to
	 * avoidance and collision. Exactly that was "sometimes does not start
	 * repairing".
	 */
	UPROPERTY(VisibleAnywhere, Category = "Worker|State", Transient)
	float RepairDistance = 100.f;

	// Target info for GoToBuild state, populated externally (e.g., by signal handler)
	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	FVector BuildAreaPosition = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	float BuildAreaArrivalDistance = 300.f;

	UPROPERTY(VisibleAnywhere, Category = "Worker|State", Transient)
	float BuildAreaRadius = 0.f;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	FVector BasePosition = FVector::ZeroVector; // Populated by external logic

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool BaseAvailable = false;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	float BaseArrivalDistance = 300.f;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool BuildingAreaAvailable = false;
	
	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool BuildingAvailable = false;
	
	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	float BuildTime = 5.f;
	
	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	FVector ResourcePosition = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool ResourceAvailable = false;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	float ResourceArrivalDistance = 300.f;

	UPROPERTY(VisibleAnywhere, Category = "Worker|State", Transient)
	float ResourceRadius = 0.f;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool UpdateMovement = true;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool AutoMining = true;

	/**
	 * Repair slot picked by UGoToRepairStateProcessor: a point on the navmesh next to the building, within repair
	 * reach, not taken by another repairing worker and as close to this worker's own approach as possible. Kept while
	 * it stays valid, so the worker walks to one fixed point instead of a ring point that turns with it (04.12.2026).
	 */
	FVector RepairSlot = FVector::ZeroVector;

	/** The friendly entity RepairSlot belongs to (unset = no slot). */
	FMassEntityHandle RepairSlotTarget;

	/** World time the worker first was in repair reach without being at its slot (< 0 = not in reach). */
	float RepairInReachSince = -1.f;
};

USTRUCT()
struct FMassCarriedResourceFragment : public FMassFragment {
    GENERATED_BODY()
    
    int32 InstanceIndex = INDEX_NONE;
    TWeakObjectPtr<UInstancedStaticMeshComponent> TargetISM;
    bool bIsCarrying = false;
    EResourceType ResourceType = EResourceType::Primary;
    FVector SocketOffset = FVector::ZeroVector;
    FVector ResourceScale = FVector(1.0f);
    FRotator ResourceRotation = FRotator::ZeroRotator;
    bool bWasVisible = false;

    float MinedAmount = 0.f;
};

USTRUCT()
struct FUnitStateFragment : public FMassFragment
{
	GENERATED_BODY()
	// Could store target entity handle here if attacking/following
	UPROPERTY()
	FMassEntityHandle TargetEntity;
	
};
