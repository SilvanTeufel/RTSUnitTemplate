// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// Part 4/10 of UnitMassTag.h (split 22.12.2026, content unchanged): AI state, alliance, sight, visibility, target, combat stats, agent characteristics, hover, patrol, path fragments.
// Include "Mass/UnitMassTag.h" to get everything; the parts include each other in their original order.

#include "Mass/UnitSignalPayloads.h"
#include "UnitAIFragments.generated.h"

//----------------------------------------------------------------------//
//  AI State Fragment
//----------------------------------------------------------------------//
USTRUCT(BlueprintType)
struct FMassAIStateFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	FEffectAreaInfo LastAreaInfo;
	
    /** Timer used for actions within the current state (e.g. attack cooldown, pause duration, time in the idle state). Reset on state change. */
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float StateTimer = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float StateTimerClient= 0.f;
	
    // Stores the delta time used by the state processor tick; used by SyncCastTime adjustments
    float DeltaTime = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool HasAttacked = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FName PlaceholderSignal = NAME_None;
	
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector StoredLocation = FVector::ZeroVector;

	/**
	 * Progress watchdog for move commands to UNREACHABLE targets.
	 * Both idle exits in RunStateProcessor require proximity to the target; if a unit is stuck
	 * far away, neither applies and the RunTag stays forever
	 * (run animation plays, the unit never moves again). NoProgressTimer measures how long
	 * the unit has not measurably moved away from LastProgressLocation.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float NoProgressTimer = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastProgressLocation = FVector::ZeroVector;

	/**
	 * Pure DIAGNOSTICS, separate from NoProgressTimer above (that one belongs to Run and Chase).
	 * UMainStateProcessor runs over ALL living units and measures here how long a
	 * unit has not moved - regardless of the state. This finally answers
	 * in WHICH state the reported "running in place" units are stuck,
	 * instead of guessing: Patrol and PatrolRandom have no progress watchdog at all.
	 */
	/**
	 * Smallest distance to the chase target reached so far. Basis of the chase watchdog.
	 * The old watchdog measured the RAW DISPLACEMENT of the unit - and a unit that
	 * jitters back and forth in front of the enemy moves more than the threshold every tick and thereby
	 * constantly resets the timer. So it could never fire. Progress means
	 * CLOSER TO THE TARGET, not "moved somehow".
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float BestTargetDistance = TNumericLimits<float>::Max();

	/**
	 * The target BestTargetDistance refers to.
	 *
	 * Without this reference the watchdog compares apples and oranges: if a unit gets a NEW
	 * move command without the Run signal firing again, the best distance to the OLD target
	 * stays valid. The distance to the new target is then naturally larger, never beats the old
	 * best mark - and the watchdog reports standstill although the unit is fully on its way.
	 * Measured on 2026-08-14: reports with offset 1300-2900 (the unit had walked far)
	 * and even one at DistZiel 21, i.e. right at the target. If the target shifts by more than
	 * the usual tolerance, the best mark is reset instead of reporting standstill.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector BestTargetRefDestination = FVector::ZeroVector;

	/**
	 * Own fields for the worker's way to the resource. Deliberately SEPARATE from BestTargetDistance
	 * (Run/Chase) and from StallDiagTimer (UMainStateProcessor) - three meters in the same field have
	 * led to false reports before.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float ResStallTimer = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector ResStallLocation = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool bResStallReported = false;

	/**
	 * The resource position last COMMANDED to the worker as move target.
	 *
	 * This field is checked against, NOT MoveTarget.Center. Center is not a stable
	 * store of the command: the server clamps it itself in UnitMovementProcessor.cpp:726 to the
	 * end of the found path (`TargetFrag->Center = PathEndLoc`) as soon as the path ends more than
	 * 10 units before the target - and that is the normal case for a resource node,
	 * because it has collision and the path ends in front of it.
	 *
	 * Checking against Center therefore measures the distance to the REACHABLE point and sets the
	 * target anew every tick; UpdateMoveTarget calls CreateNewAction, the movement restarts endlessly
	 * and the worker runs in place. Measured on 2026-08-14: [ResourceRetarget] fired
	 * for the same resource positions in EVERY frame (173, 174, ...).
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastCommandedResourcePosition = FVector::ZeroVector;

	/**
	 * Own counter for the casting state (user item 8: BroodHive stuck in casting).
	 *
	 * Deliberately SEPARATE from StateTimer: that one is the suspect. If this counter grows
	 * while StateTimer stands still, someone resets StateTimer. If both grow beyond
	 * CastTime, EndCast fires without effect. If CastTime is simply huge, you see that
	 * immediately as well.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float CastDiagTimer = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float CastDiagLastStateTimer = -1.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool bCastDiagReported = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float StallDiagTimer = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector StallDiagLocation = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool bStallDiagReported = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool SwitchingState = false;

	/**
	 * How long SwitchingState has been set. Basis for the watchdog in
	 * RTSUnitUtils::TickSwitchingStateWatchdog.
	 *
	 * SwitchingState means "switch in progress" and is only cleared when the
	 * signal handler actually performs the switch. If the signal is lost or the handler
	 * bails out earlier, the flag stays - and because every exit
	 * from Pause, Attack and Chase checks for !SwitchingState, the unit is then
	 * permanently frozen. Measured on 2026-08-10: constantly 7 to 9 units
	 * at once, for minutes, with long expired cooldown.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float SwitchingStateTime = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool SwitchingStateClient = false;
	
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float BirthTime = TNumericLimits<float>::Max();

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float DeathTime = TNumericLimits<float>::Max();
	/** How many overlaps this target has *per team* (any overlap). */

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool CanMove = true;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool IsInitialized = true;
	
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool CanAttack = true;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool HoldPosition = false;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float ExtendedLoseSightTimer = 0.f;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool bHasExtendedLoseSight = false;

    /**
     * Extra DETECTION range (cm) granted for ExtendedLoseSightTimer seconds after this unit was hit
     * while it had no target of its own, so it can turn around and find an attacker that stands
     * outside its normal SightRadius. See ApplyAttackedDetectionBonus at the bottom of this file.
     *
     * DELIBERATELY a separate field instead of scaling FMassCombatStatsFragment::SightRadius /
     * LoseSightRadius: those two are re-synced from the actor every PrePhysics tick by
     * UUnitActorToFragmentSyncProcessor::SyncCombatStats (which is what broke the previous
     * implementation), and SightRadius additionally drives fog-of-war reveal, enemy-unit reveal and
     * the minimap radius. Only UDetectionProcessor adds this bonus, so the boost stays invisible to
     * the player's vision.
     */
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float DetectionBonusRadius = 0.f;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    uint8 ProjectileFireCounter = 0;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float LastProjectileSpread = 0.f;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    int32 LastProjectileCount = 1;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool LastIsBouncingNext = false;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool LastIsBouncingBack = false;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float LastZOffset = 0.f;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool LastDisableAutoZOffset = false;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float LastTwinProjectileDistance = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	TSubclassOf<class AProjectile> LastProjectileClass;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float LastProjectileSpeed = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float LastHomingInitialAngle = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float LastHomingRotationSpeed = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float LastHomingMaxSpiralRadius = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float LastHomingInterpSpeed = 2.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool LastbFollowTarget = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	uint32 LastTargetNetID = 0;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastProjectileTargetLocation = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastProjectileScale = FVector::OneVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	TSubclassOf<class UGameplayEffect> LastProjectileEffect;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	TSubclassOf<class UGameplayEffect> LastProjectileEffect2;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	TSubclassOf<class UGameplayEffect> LastProjectileEffect3;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float LastProjectileDamage = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastProjectileSpawnOffset = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	int32 LastProjectileMaxPiercedTargets = 1;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	uint8 SyncIdleCount = 0;

};

template<>
struct TMassFragmentTraits<FMassAIStateFragment>
{
	static constexpr bool AuthorAcceptsItsNotTriviallyCopyable = true;
};


USTRUCT()
struct FMassAllianceFragment : public FMassFragment
{
	GENERATED_BODY()
	UPROPERTY(Transient)
	int64 AlliedTeamsMask = 0;
};

USTRUCT()
struct FMassSightFragment : public FMassFragment
{
	GENERATED_BODY()
	
	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> TeamOverlapsPerTeam;

	/** How many overlaps this target has *per team* from detectors that can see invisibles. */
	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> DetectorOverlapsPerTeam;

	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> AttackerTeamOverlapsPerTeam;
	
	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> ConsistentDetectorOverlapsPerTeam;

	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> ConsistentTeamOverlapsPerTeam;

	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> ConsistentAttackerTeamOverlapsPerTeam;
	
};

USTRUCT()
struct FMassVisibilityFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	bool bIsMyTeam = false;

	UPROPERTY(Transient)
	bool bIsOnViewport = false;

	UPROPERTY(Transient)
	bool bIsVisibleEnemy = false;

	UPROPERTY()
	float VisibilityOffset = 150.f;

	UPROPERTY()
	bool bAffectedByFogOfWar = true;

	UPROPERTY()
	float LastHealthChangeTime = -100.f;

	UPROPERTY()
	float LastLevelUpTime = -100.f;

	UPROPERTY()
	float LastHealth = -1.f;

	UPROPERTY()
	float LastShield = -1.f;

	UPROPERTY()
	float LastVisibleTime = -100.f;

	// Per-unit health widget telemetry
	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	float HealthWidgetLastOpenToggleTime = -100.f;

	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	float HealthWidgetOpenAccumulated = 0.f;

	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	float HealthWidgetCurrentOpenTime = 0.f;

	UPROPERTY()
	bool bHealthWidgetWasOpen = false;

	// Optimization flags to avoid redundant calls to Actor
	bool bLastIsMyTeam = false;
	bool bLastIsOnViewport = false;
	bool bLastIsVisibleEnemy = false;
	bool bLastIsInvisible = false;

	bool bLastOpenHealthWidget = false;
	bool bLastShowLevelOnly = false;
};

//----------------------------------------------------------------------//
//  AI Target Fragment
//----------------------------------------------------------------------//
USTRUCT()
struct FMassAITargetFragment : public FMassFragment
{
    GENERATED_BODY()

    /** The current target entity. May be invalid (TargetEntity.IsSet() == false). */
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    FMassEntityHandle TargetEntity;

    /** The last known position of the target. Useful when the target goes out of sight. */
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    FVector LastKnownLocation = FVector::ZeroVector;

    /** Indicates whether a valid target is currently tracked/targeted. Set by a TargetAcquisitionProcessor. */
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool bHasValidTarget = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool bRotateTowardsAbility = false;
	
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool IsFocusedOnTarget = false;

	/** The set of entities this detector currently believes it can see. */
	TSet<FMassEntityHandle> PreviouslySeen;

	/** The set well build fresh each tick. */
	TSet<FMassEntityHandle> CurrentlySeen;
	
	UPROPERTY(VisibleAnywhere, Category = "AI|Ability", Transient)
	FVector AbilityTargetLocation = FVector::ZeroVector;

	/**
	 * The unit an ability was aimed at (the mouse hit's actor), unset for ground targets. While the caster casts,
	 * the server moves AbilityTargetLocation along with it (UCastingStateProcessor), so a charging unit keeps turning
	 * towards a moving target (12.12.2026: ZeroFrame railgun); clients get the location through the replication.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI|Ability", Transient)
	FMassEntityHandle AbilityTargetEntity;


	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FMassEntityHandle FriendlyTargetEntity;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastKnownFriendlyLocation = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float FollowRadius = 200.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float FollowOffset = 0.f;

	/**
	 * Follow WITH attack command (Server_SetUnitsFollowTarget with AttackT = true).
	 *
	 * WHY (10.11.2026): summons (GA_Summon_Parent_AH) follow their summoner with AttackT = true -
	 * but the flag was evaluated nowhere. Following units do not hunt enemies (Idle/Run/Chase bail out with
	 * an active FriendlyTargetEntity), so the small krakens of the KrakenBoss only ran after the boss and
	 * never attacked. With the flag they pursue enemies as long as they stay within FollowEngageLeash of the
	 * leader; after that they return to him. Since 07.12.2026 the normal follow command (flag false) fights too,
	 * only on the shorter leash PassiveFollowEngageLeash.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool bFollowEngagesEnemies = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float FollowEngageLeash = 2500.f;

	/**
	 * Leash of the normal follow command (bFollowEngagesEnemies false): followers fight enemies while they stay
	 * within this distance of the leader (at least FollowRadius + 600), then return to their follow slot.
	 *
	 * WHY (07.12.2026): passive followers went Idle -> Pause (enemy in range) and Pause/Attack threw them straight
	 * back to Idle because they were "too far from their follow slot" (the slot turns with the leader). Every
	 * switch reset the attack cooldown, so they flickered between states and never shot.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float PassiveFollowEngageLeash = 1200.f;

	/**
	 * Hysteresis of the follow leash (per machine, not replicated): set when the follower got further than the
	 * leash from the leader, cleared only when it is back within FollowLeashReturnFraction of it. Written by
	 * RTSUnitUtils::FollowerMayEngage from the entity's own processing.
	 */
	mutable bool bFollowLeashBroken = false;
};

//----------------------------------------------------------------------//
//  Combat Stats / Attributes Fragment
//----------------------------------------------------------------------//
USTRUCT()
struct FMassCombatStatsFragment : public FMassFragment
{
    GENERATED_BODY()

    // --- Core attributes ---
    UPROPERTY(EditAnywhere, Category = "Stats")
    float Health = 100.f;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float MaxHealth = 100.f;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float AttackRange = 150.f;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float AttackDamage = 10.f;

    /** Attacks per second. Used to calculate cooldown/pause duration. */
    UPROPERTY(EditAnywhere, Category = "Stats")
    float AttackDuration = 0.7f;

    /** Mirrors AUnitBase::PlayRateRunTimeCalculation - see there. */
    UPROPERTY(EditAnywhere, Category = "Stats")
    bool bPlayRateRunTimeCalculation = true;

    /** Mirrors AUnitBase::SpawnProjectileAtPercentage - see there. */
    UPROPERTY(EditAnywhere, Category = "Stats")
    float SpawnProjectileAtPercentage = 0.f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	float ContinuousAttackDuration = 1.0f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	float IsAttackedDuration = 0.5f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	float CastTime = 2.f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	bool IsInitialized = true;
	
    UPROPERTY(EditAnywhere, Category = "Stats")
    bool bIsInitializedOnClient = false;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float RunSpeed = 600.f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	float RotationSpeed = 360.0f;
	
    UPROPERTY(EditAnywhere, Category = "Stats")
    int32 TeamId = 0;

	UPROPERTY(EditAnywhere, Category = "Stats")
	int32 SquadId = 0;
    // --- Additional attributes (examples based on your code) ---
    UPROPERTY(EditAnywhere, Category = "Stats")
    float Armor = 0.f;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float MagicResistance = 0.f;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float Shield = 0.f; // Current shield value

    UPROPERTY(EditAnywhere, Category = "Stats")
    float MaxShield = 0.f; // Maximum shield

    /** Sight range for target acquisition. */
    UPROPERTY(EditAnywhere, Category = "Stats")
    float SightRadius = 2000.f;

    /** Distance beyond which a target is lost. */
    UPROPERTY(EditAnywhere, Category = "Stats")
    float LoseSightRadius = 2500.f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	float LoseSightRadiusFactor = 2.f;
	
	UPROPERTY(EditAnywhere, Category = "Stats")
	float LoseSightRadiusFactorTimer = 2.f;
	
    /** Duration of the pause between attacks (could also be calculated from AttackSpeed). */
    UPROPERTY(EditAnywhere, Category = "Stats")
    float PauseDuration = 0.5f;

     /** Flag whether the unit uses projectiles. */
   UPROPERTY(EditAnywhere, Category = "Stats")
    bool bUseProjectile = false;

	/** Direct-fire ranged unit: only shoots with a free line to the target (URTSLineOfSightSubsystem). */
	UPROPERTY(EditAnywhere, Category = "Stats")
	bool bRequiresLineOfSight = false;

	UPROPERTY(EditAnywhere, Category = "Stats")
	bool bCanMoveWhileAttacking = false;
	
	UPROPERTY(EditAnywhere, Category = "Stats")
	bool bRotatesToMovementIfMoveWhileAttacking = false;
	
	UPROPERTY(EditAnywhere, Category = "Stats")
	float MinRange = 0.f;
};

/**
 * "I got hit by someone I cannot see" - temporarily widens the VICTIM's detection range.
 *
 * Applied when a unit takes a hit while it has no target of its own, so it can acquire the attacker
 * even when the attacker outranges its SightRadius. Does nothing if the victim is already fighting
 * (bHasValidTarget), which is the "if it is not already attacking itself" rule.
 *
 * The bonus lifts the effective detection radius to SightRadius * LoseSightRadiusFactor and lasts
 * LoseSightRadiusFactorTimer seconds (both are per-unit properties on UMassActorBindingComponent).
 * UMainStateProcessor::HandleLoseSightExtension counts it down and clears it.
 *
 * Detection ONLY: UDetectionProcessor adds DetectionBonusRadius to its radii, while
 * UUnitSightProcessor, the fog-of-war circle and the minimap keep using the unmodified SightRadius.
 * Re-triggering while already active refreshes the timer and keeps the larger of the two bonuses.
 */
inline void ApplyAttackedDetectionBonus(FMassAIStateFragment& VictimState,
                                        const FMassAITargetFragment& VictimTarget,
                                        const FMassCombatStatsFragment& VictimStats)
{
	// Already hunting something -> no NEW bonus. A running one is refreshed, though: it is what let the unit see
	// the shooter in the first place. Left to run out while the unit walks up to a tower that outranges its sight
	// (a Walltower behind an EnergyWall), the unit lost the tower again at LoseSightRadius, walked back to where it
	// came from, got shot, saw the tower ... - the back and forth in front of walls.
	if (VictimTarget.bHasValidTarget && !VictimState.bHasExtendedLoseSight)
	{
		return;
	}

	const float Factor = FMath::Max(1.f, VictimStats.LoseSightRadiusFactor);
	const float Bonus = VictimStats.SightRadius * (Factor - 1.f);

	VictimState.DetectionBonusRadius = FMath::Max(VictimState.DetectionBonusRadius, Bonus);
	VictimState.ExtendedLoseSightTimer = FMath::Max(0.f, VictimStats.LoseSightRadiusFactorTimer);
	VictimState.bHasExtendedLoseSight = true;
}


//----------------------------------------------------------------------//
//  Agent Characteristics Fragment
//----------------------------------------------------------------------//
USTRUCT()
struct FMassAgentCharacteristicsFragment : public FMassFragment
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bIsFlying = false;

	/** ABuildingBase::bKeepSpawnHeight: no ground following, the spawn height stays. */
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool bKeepSpawnHeight = false;

	/** The owner is an ABuildingBase. Separation leaves buildings out (the navmesh keeps units off them). */
	UPROPERTY(VisibleAnywhere, Category = "Characteristics")
	bool bIsBuilding = false;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float FlyHeight = 500.f;

	/** Air units only: height offset (uu) the separation pass wants so overlapping flyers pass above / below
	 *  each other (UUnitSeparationProcessor::bAirHeightAvoidance). 0 = nobody overlaps. */
	UPROPERTY(Transient)
	float AirAvoidOffsetTarget = 0.f;

	/** The offset actually flown now, eased towards AirAvoidOffsetTarget every frame by the transform sync. */
	UPROPERTY(Transient)
	float AirAvoidOffset = 0.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float LastGroundLocation = 0.f;

	// ================================================================================================
	// LUX-ANPASSUNG (28.08.2026) - rescue when a unit falls through the map.
	// Must be carried over when merging into the original template. See REAPPLY_AFTER_PLUGIN_SWAP.md.
	//
	// LastGroundLocation alone is not enough as a rescue anchor: it is only a HEIGHT. A unit slipping
	// sideways through a gap would be pulled up at the same XY spot - i.e. exactly
	// where the hole is. Hence the complete last safe position.
	// ================================================================================================

	/** Last position at which the unit demonstrably stood on ground (incl. capsule offset). */
	UPROPERTY(Transient)
	FVector LastSafeLocation = FVector::ZeroVector;

	/** Only true once LastSafeLocation has actually been set (otherwise (0,0,0) would be a target). */
	UPROPERTY(Transient)
	bool bHasSafeLocation = false;

	/** How long the unit has continuously had no ground below it (seconds). */
	UPROPERTY(Transient)
	float TimeWithoutGround = 0.f;
	// ===================== ENDE LUX-ANPASSUNG =======================================================

    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bCanOnlyAttackFlying = true;

    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bCanOnlyAttackGround = true;
	
    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bIsInvisible = false;

    /**
     * Takes no damage. Default OFF - for all units.
     *
     * Meant for abilities that make a unit temporarily invulnerable. The value is mirrored by the
     * actor (UUnitActorToFragmentSyncProcessor) so that Mass processors see it too,
     * without having to touch the actor.
     */
    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bIsInvulnerable = false;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool bCanBeInvisible = false;
	
    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bCanDetectInvisible = false;

    /** UMassActorBindingComponent::bResistPush: separation pushes others away from this unit, never this unit. */
    bool bResistPush = false;

    /** UMassActorBindingComponent::PushWeight: > 0 = fixed weight, 0 = from the footprint (see GetPushWeight). */
    float PushWeight = 0.f;

    /**
     * How heavy this unit is for separation and avoidance (12.12.2026: tanks were shoved aside by soldiers).
     * Only the ratio between two units matters. Automatic: the footprint area relative to a 40 uu soldier, so a tank
     * with 150 uu radius weighs ~14. bResistPush = practically infinite.
     */
    float GetPushWeight() const
    {
        if (bResistPush)
        {
            return 1.e6f;
        }
        return GetFootprintWeight();
    }

    /**
     * GetPushWeight without bResistPush (20.12.2026): used where a resist-push unit acts by its real size, e.g. an
     * idle EdgeDancer stepping aside for an allied mover (bResistPush is about holding ground in a fight).
     */
    float GetFootprintWeight() const
    {
        if (PushWeight > 0.f)
        {
            return PushWeight;
        }
        const float Area = (bUseBoxComponent && BoxExtent.X > 0.f && BoxExtent.Y > 0.f)
            ? 4.f * BoxExtent.X * BoxExtent.Y
            : PI * FMath::Square(CapsuleRadius);
        return FMath::Max(Area / (PI * 40.f * 40.f), 0.1f);
    }

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool CanManipulateNavMesh = true;
	
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float DespawnTime = 5.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float HideActorTime = 3.f;

	// Time (seconds since death) at which a dead ISM unit/building swaps its pooled visual to a random
	// ruin mesh. Clamped into (HideActorTime, DespawnTime) at bind (hide first, reveal before despawn).
	// 0 = disabled. Copied from UMassActorBindingComponent (non-zero only when bSpawnRuinOnDeath + a valid
	// window + RuinMeshArray set).
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float SwitchToRuinMeshTime = 0.f;

	// Set true once the ruin swap has been applied (or permanently skipped) for this entity. Gates the
	// LEVEL-triggered SwitchToRuin signal so it keeps re-firing until the swap succeeds — this lets a
	// client that hasn't yet received the replicated UnitIndex (the deterministic seed) retry instead of
	// missing the ruin forever — then stops. Also the single idempotency guard for the swap handler.
	UPROPERTY(Transient)
	bool bRuinApplied = false;

	// --- Optional corpse dissolve (see UMassActorBindingComponent). ---
	// Seconds since death at which the dissolve starts. Copied from the component.
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float DissolveStartTime = 0.f;

	// Seconds over which the dissolve ramps 0->1. Copied as 0 by MassActorBindingComponent unless a
	// DissolveMaterial is set AND its duration > 0, so the death processor treats DissolveDuration > 0
	// as the single "dissolve enabled" test (no material ref needed on the fragment).
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float DissolveDuration = 0.f;

	// Set true once the DissolveMaterial has been applied (SKM dynamic-material created / ISM pool swapped)
	// for this entity — the one-shot apply guard. The fade amount keeps updating each tick regardless.
	UPROPERTY(Transient)
	bool bDissolveApplied = false;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool RotatesToMovement = true;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool RotatesToEnemy = true;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float RotationSpeed = 15.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float LastActorSyncTime = 0.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	FTransform PositionedTransform;

	// Dirty-Flag — set by ActorTransformSyncProcessor when PositionedTransform changes,
	// read and reset by PlacementProcessor to skip redundant UpdateInstanceTransform calls
	UPROPERTY(Transient)
	bool bTransformDirty = true;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float CapsuleHeight = 88.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float CapsuleRadius = 60.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool bUseBoxComponent = false;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	FVector BoxExtent = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	FVector Scale = FVector::OneVector;

	// HUD-ONLY selection-indicator footprint override (X/Y half extents in the unit's local
	// frame). When both components are > 0, DrawAllSelectedUnitsIndicators draws these instead
	// of CapsuleRadius/BoxExtent. Seeded for construction sites from the finished building's
	// footprint (AConstructionUnit::SeedIndicatorFootprint) at Mass binding. Deliberately NOT
	// used by gameplay reach/hover (GetRadiusInDirection, hover picking, healthbars) — those
	// keep the unit's own collision so approach/repair distances stay unchanged.
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	FVector2D IndicatorFootprintOverride = FVector2D::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float VerticalDeathRotationMultiplier = 0.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool GroundAlignment = true;
    // UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Characteristics")
    // bool bIsOnPlatform = false; // Your platform flag

	/**
	 * Top edge of the VISIBLE unit, relative to the actor center. 0 = not captured.
	 *
	 * Neither the capsule nor the box describes what is on screen: the capsule is designed for
	 * movement, the box for the footprint. The hover, however, needed exactly the visible part -
	 * a maximum of both only hits it by chance and, depending on the unit, comes out too high or too
	 * low. Captured once at binding from the mesh bounds.
	 */
	UPROPERTY()
	float VisualTopOffset = 0.f;

	/**
	 * Bottom edge of the VISIBLE unit, relative to the actor center. Counterpart to VisualTopOffset,
	 * so normally NEGATIVE. 0 = not captured.
	 *
	 * So far the bottom of the hit capsule was built from the capsule half height. User statement
	 * of 24.09.2026: the ISM is sometimes larger than the capsule. Then the hit capsule is
	 * too high at the bottom, by exactly the difference - regardless of whether the top edge is right.
	 */
	UPROPERTY()
	float VisualBottomOffset = 0.f;

	/**
	 * Actor Z scale at the time VisualTopOffset/VisualBottomOffset were captured.
	 *
	 * Both offsets are in WORLD units and thus already carry the scale at capture time.
	 * User statement of 24.09.2026: ISMs are also scaled - if the
	 * scale changes afterwards, both values are wrong. With this reference value they can be
	 * converted to the current scale instead of capturing the offsets again.
	 */
	UPROPERTY()
	float VisualCaptureScaleZ = 0.f;

	// ------------------------------------------------------------------------------------------
	// HOVER SHAPES (01.10.2026)
	//
	// User requirement: the hover hits when the mouse ray hits ONE of three shapes - the
	// real capsule, the real BoxCollision box or the mesh box. Each shape is checked ONLY with its
	// own dimensions. The earlier mix (radius from the box via GetRadiusInDirection,
	// height from VisualTop/BottomOffset, bottom edge min(VisualBottom, -CapsuleHeight)) inflated the
	// hit area of the DataCenter far beyond the image.
	//
	// All placements are in the ACTOR FRAME (actor rotation removed, scale NOT), i.e. in
	// world units of the capture scale HoverCaptureScale. Captured once in
	// UMassActorBindingComponent::InitializeMassEntityStatsFromOwner; the hover converts to the current pose via the
	// ratio current scale / HoverCaptureScale.
	// ------------------------------------------------------------------------------------------

	/** true = the hover shapes below are captured. false = the hover only uses CapsuleRadius/CapsuleHeight. */
	UPROPERTY()
	bool bHoverShapesCaptured = false;

	/**
	 * true = the shapes are anchored on LastGroundLocation + CapsuleHeight instead of the transform
	 * fragment's Z (stationary units, i.e. buildings). See RTSUnitGeometry::GetAnchor.
	 */
	UPROPERTY()
	bool bHoverGroundAnchored = false;

	/** Height a ground-anchored building is lifted by (AMassUnitBase::MulticastMoveUnitLinear, the raised reactor). */
	UPROPERTY()
	float HoverLiftZ = 0.f;

	/** Real capsule: radius and half height of the CollisionCylinder, WITHOUT AdditionalCapsuleRadius. */
	UPROPERTY()
	float HoverCapsuleRadius = 0.f;

	UPROPERTY()
	float HoverCapsuleHalfHeight = 0.f;

	/** Capsule center in the actor frame (for ACharacter the root, so practically 0). */
	UPROPERTY()
	FVector3f HoverCapsuleCenter = FVector3f::ZeroVector;

	/** Real BoxCollision box (tag BoxCollision): center and rotation in the actor frame, scaled half extent in box axes. */
	UPROPERTY()
	bool bHoverHasBox = false;

	UPROPERTY()
	FVector3f HoverBoxCenter = FVector3f::ZeroVector;

	UPROPERTY()
	FVector3f HoverBoxExtent = FVector3f::ZeroVector;

	UPROPERTY()
	FQuat4f HoverBoxRotation = FQuat4f::Identity;

	/** Mesh box from AConstructionUnit::ComputeVisualBounds in the actor frame: center and half extent. */
	UPROPERTY()
	bool bHoverHasMesh = false;

	UPROPERTY()
	FVector3f HoverMeshCenter = FVector3f::ZeroVector;

	UPROPERTY()
	FVector3f HoverMeshExtent = FVector3f::ZeroVector;

	/** Actor scale when the hover shapes were captured. */
	UPROPERTY()
	FVector3f HoverCaptureScale = FVector3f::OneVector;

	/**
	 * Coarse test: vertical cylinder around the entity axis that encloses all three shapes
	 * (horizontal reach, bottom/top edge relative to the entity center). Pre-filter only - a
	 * hit here decides NOTHING, only the three exact tests do.
	 */
	UPROPERTY()
	float HoverBroadRadius = 0.f;

	UPROPERTY()
	float HoverBroadBottom = 0.f;

	UPROPERTY()
	float HoverBroadTop = 0.f;

	float GetRadiusInDirection(const FVector& WorldDirection, const FRotator& WorldRotation) const
	{
		if (!bUseBoxComponent) return CapsuleRadius;
        
		FVector LocalDir = WorldRotation.UnrotateVector(WorldDirection);
		LocalDir.Z = 0.f;
		if (LocalDir.IsNearlyZero()) return 0.f;
		LocalDir.Normalize();
        
		return 1.0f / FMath::Max(FMath::Abs(LocalDir.X) / BoxExtent.X, FMath::Abs(LocalDir.Y) / BoxExtent.Y);
	}
};


USTRUCT()
struct FMassHoverFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	int32 HoveredInstanceIndex = INDEX_NONE;

	UPROPERTY(Transient)
	TWeakObjectPtr<UInstancedStaticMeshComponent> HoveredISM;

	UPROPERTY(Transient)
	TWeakObjectPtr<USkeletalMeshComponent> HoveredMesh;

	UPROPERTY(Transient)
	bool bIsHovered = false;

	UPROPERTY(Transient)
	uint64 LastStartSignalFrame = 0;

	UPROPERTY(Transient)
	uint64 LastEndSignalFrame = 0;
};


//----------------------------------------------------------------------//
//  Patrol Fragment
//----------------------------------------------------------------------//
USTRUCT()
struct FMassPatrolFragment : public FMassFragment
{
    GENERATED_BODY()

    /** Index of the current waypoint in a waypoint list (not defined here) or INDEX_NONE if no patrol is active/configured. */
    UPROPERTY(VisibleAnywhere, Category = "AI|Patrol", Transient)
    int32 CurrentWaypointIndex = INDEX_NONE;

    /** The target position of the current waypoint (set by the patrol logic processor). */
    UPROPERTY(VisibleAnywhere, Category = "AI|Patrol", Transient)
    FVector TargetWaypointLocation = FVector::ZeroVector;

    /** Should the patrol loop? */
    UPROPERTY(EditAnywhere, Category = "AI|Patrol")
    bool bLoopPatrol = true;

    /** Should patrol randomly within a radius around the waypoint? (replaces PatrolCloseToWaypoint) */
    UPROPERTY(EditAnywhere, Category = "AI|Patrol")
    bool bPatrolRandomAroundWaypoint = false;

	UPROPERTY(EditAnywhere, Category = "AI|Patrol")
	bool bSetUnitsBackToPatrol = false;

	UPROPERTY(EditAnywhere, Category = "AI|Patrol")
	float SetUnitsBackToPatrolTime = 3.f;
    /** Radius for random patrol around the waypoint. */
    UPROPERTY(EditAnywhere, Category = "AI|Patrol", meta=(EditCondition="bPatrolRandomAroundWaypoint"))
    float RandomPatrolRadius = 500.f;

	UPROPERTY(EditAnywhere, Category = "AI|Patrol", meta=(EditCondition="bPatrolRandomAroundWaypoint"))
	float IdleChance = 70.f;
	
    /** Minimum/maximum idle time for random patrol. */
    UPROPERTY(EditAnywhere, Category = "AI|Patrol", meta=(EditCondition="bPatrolRandomAroundWaypoint"))
    float RandomPatrolMinIdleTime = 2.0f;
	
    UPROPERTY(EditAnywhere, Category = "AI|Patrol", meta=(EditCondition="bPatrolRandomAroundWaypoint"))
    float RandomPatrolMaxIdleTime = 5.0f;

	
    // There could also be a reference here to an FMassEntityHandle list with waypoint entities
    // or a TArray<FVector> with positions, depending on how you manage waypoints.
};

//----------------------------------------------------------------------//
//  Unit Path Fragment (queued waypoints)
//----------------------------------------------------------------------//
USTRUCT()
struct FMassUnitPathFragment : public FMassFragment
{
    GENERATED_BODY()

    // Queued waypoints in world space
    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    TArray<FVector> Waypoints;

    // Index of the current waypoint we are moving towards
    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    int32 CurrentIndex = 0;

    // Acceptance radius for considering a waypoint reached (in cm)
    UPROPERTY(EditAnywhere, Category = "AI|Path")
    float AcceptanceRadius = 100.f;

    // Path behavior while waypoints pending
    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    bool bIgnoreEnemiesDuringPath = false;   // Shift + RightClick

    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    bool bAttackMoveDuringPath = false;      // Shift + AttackMove

    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    bool bAttackToggled = false;

    // Fallback for stuck units
    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    float StuckTimer = 0.f;

    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    FVector LastLocation = FVector::ZeroVector;
};
