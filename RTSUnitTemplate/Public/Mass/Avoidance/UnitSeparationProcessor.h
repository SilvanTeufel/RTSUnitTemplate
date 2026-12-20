// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityTypes.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "Mass/UnitMassTag.h"
#include "MassNavigationFragments.h"
#include "MassEntityQuery.h"
#include "UnitSeparationProcessor.generated.h"

struct FMassExecutionContext;

	/**
	 * Applies a lateral repulsion force between nearby units to avoid clumping.
	 * Includes all active states (Attack, Run, Chase, Pause, Build, Repair).
	 * Uses FMassForceFragment so the existing movement processor can consume it.
	 */
UCLASS()
class RTSUNITTEMPLATE_API UUnitSeparationProcessor : public UMassProcessor
{
	GENERATED_BODY()
public:
	UUnitSeparationProcessor();

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	bool Debug = false;

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	// Throttling
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float ExecutionInterval = 0.1f;
	
	// Separate repulsion strengths for friendly vs enemy interactions
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float RepulsionStrengthFriendly = 50.f;

	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float RepulsionStrengthEnemy = 30.f;

	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float RepulsionStrengthWorker = 2.f;

	// If true, only apply separation to units that share the same target entity.
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	bool bOnlySeparateWhenSameTarget = false;

	// Optional cap to limit checks radius (performance). 0 disables extra culling.
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float MaxCheckRadius = 400.f;

	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float DistanceMultiplierFriendly = 1.2f;
	
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float DistanceMultiplierEnemy = 1.0f;

	/**
	 * Units with a "BoxCollision"-tagged box (FMassAgentCharacteristicsFragment::bUseBoxComponent) keep their
	 * distance by that box instead of the capsule: each side contributes the center-to-box-edge distance along
	 * the line between the two centers (GetRadiusInDirection, rotated with the actor). Units without a box
	 * keep using their capsule radius. Approximation along the center line, not an exact box-box test.
	 * false = old behavior (capsule radius for everyone).
	 */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation")
	bool bUseBoxShapeForSeparation = true;

	/**
	 * Units that are not pushed (idle, frozen, just spawned) still count as obstacles: a moving unit is pushed off
	 * them. Before 18.12.2026 they were left out of the pass completely, so units walked through standing tanks and
	 * two units sent to the same point stood inside each other. Buildings stay out (navmesh).
	 */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation")
	bool bStandingUnitsAreObstacles = true;

	/**
	 * When one unit of a pair holds its ground (clearly heavier, standing while it attacks, not pushable, or the
	 * target of a melee attacker), the other one is moved out of the footprint directly - at most this many uu per
	 * pass (server only, never off the navmesh). The force alone lost against the unit's own steering: units walked
	 * through tanks. 0 = force only (old behaviour).
	 */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation", meta = (ClampMin = "0"))
	float HardDepenetrationPerRun = 20.f;

	/**
	 * Heavy units take the push of units of similar weight damped by 1 / sqrt(weight) (at least
	 * MinHeavyPushResponse): two tanks no longer shove each other around like two soldiers.
	 */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation")
	bool bHeavyUnitsAreInert = true;

	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation", meta = (ClampMin = "0.05", ClampMax = "1"))
	float MinHeavyPushResponse = 0.35f;

	/**
	 * A melee attacker makes way for the unit it attacks (enemies only): melee units used to shove their targets
	 * across the ground while they hit them.
	 */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation")
	bool bMeleeAttackerYieldsToTarget = true;

	/**
	 * Air units also make way in height: when two flyers overlap horizontally, the one already higher (on a
	 * tie the bigger one) climbs and the other one dips, so they pass above / below each other instead of
	 * flying through each other. Covers every live flyer (idle, moving, attacking) - the lateral push above
	 * skips moving and idle units. The result goes into FMassAgentCharacteristicsFragment::AirAvoidOffsetTarget,
	 * UActorTransformSyncProcessor eases it into the fly height.
	 */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|AirSeparation")
	bool bAirHeightAvoidance = true;

	/** Flyers count as overlapping below (radius A + radius B) * this. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|AirSeparation", meta = (ClampMin = "0.1"))
	float AirAvoidDistanceMultiplier = 1.25f;

	/** Height gap wanted at full overlap, as a fraction of (radius A + radius B); each side moves half. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|AirSeparation", meta = (ClampMin = "0"))
	float AirAvoidHeightFactor = 1.0f;

	/** Highest climb (uu) from all neighbours together. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|AirSeparation", meta = (ClampMin = "0"))
	float AirAvoidMaxUp = 350.f;

	/** A new height target closer than this (uu) to the old one is ignored - no bobbing in clumps. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|AirSeparation", meta = (ClampMin = "0"))
	float AirAvoidDeadband = 15.f;

	/** Deepest dip as a fraction of the unit's FlyHeight (keeps it off the ground). */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|AirSeparation", meta = (ClampMin = "0", ClampMax = "0.9"))
	float AirAvoidMaxDownFraction = 0.45f;
private:
	void UpdateAirHeightAvoidance(FMassEntityManager& EntityManager, FMassExecutionContext& Context);

	FMassEntityQuery AirQuery;

	/**
	 * Wie weit in Schubrichtung geprueft wird, ob dort noch Navigationsnetz liegt (uu).
	 *
	 * Groesser = die Einheit wird frueher gestoppt, bleibt also weiter von Kanten entfernt.
	 * Kleiner  = sie darf dichter an die Kante, wird aber spaeter gestoppt.
	 * 0 schaltet die Pruefung ab und stellt das alte Verhalten her.
	 */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation")
	float SeparationNavLookahead = 120.f;

	FMassEntityQuery EntityQuery;

	/** Every live unit (idle included): obstacles for bStandingUnitsAreObstacles and the hard depenetration. */
	FMassEntityQuery ObstacleQuery;
	
	float TimeSinceLastRun = 0.f;

	/**
	 * Push of the last pass per unit, paid out evenly over the frames until the next pass (DeltaTime /
	 * ExecutionInterval each frame - same total). It used to go in as one kick every ExecutionInterval: a sideways jolt
	 * on a 0.1 s rhythm that swung tanks squeezing between two others left and right (05.12.2026).
	 */
	TMap<FMassEntityHandle, FVector> SpreadPush;

	/**
	 * Hard depenetration and attack nudges of the last pass, paid out over the frames until the next pass like
	 * SpreadPush (already checked against the navmesh when the pass ran). They used to be applied as one jump per pass
	 * (up to 20 uu every 0.1 s): pushed units visibly jerked (19.12.2026).
	 */
	TMap<FMassEntityHandle, FVector> SpreadDepen;

	/** Units that make way alone (hard depenetration) and also take force: force x this. The depenetration already
	 *  takes them out of the footprint; the full force on top gave running units shoved by a tank too much swing. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation", meta = (ClampMin = "0", ClampMax = "1"))
	float MakeWayAloneForceScale = 0.5f;

	/**
	 * A standing unit (idle, patrol idle, or attack / pause without a target) that is shoved slowly turns towards
	 * the direction it is shoved in, at most this many degrees per second (never faster than its own turn rate).
	 * 0 = it keeps its heading (old behaviour).
	 */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation", meta = (ClampMin = "0"))
	float ShovedTurnDegreesPerSecond = 90.f;

	/**
	 * Idle units step aside for allied units that run or chase through them (same team only): a unit standing in the
	 * corridor a mover sweeps within MakeWayLookAhead steps sideways out of it before they touch, so the mover is not
	 * blocked and does not get stuck. A clearly heavier stander (RTSPushWeight::HeavyRatio) keeps standing. Server only,
	 * never off the navmesh; CVar RTS.Sep.MakeWay 0 switches it off live.
	 */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation")
	bool bAlliesMakeWay = true;

	/** How far ahead of the mover's front (uu) standing allies start stepping aside. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation", meta = (ClampMin = "0"))
	float MakeWayLookAhead = 250.f;

	/** Gap (uu) beyond both footprints the stander steps out to. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation", meta = (ClampMin = "0"))
	float MakeWayMargin = 20.f;

	/** Largest side step per pass (uu, paid out over the pass like SpreadDepen): 12 per 0.1 s = 120 uu/s. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Separation", meta = (ClampMin = "0"))
	float MakeWayStepPerRun = 12.f;

	/** Units whose SpreadDepen this pass is only a make-way side step: they do not turn towards it. */
	TSet<FMassEntityHandle> SpreadMakeWayOnly;
};
