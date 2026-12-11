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
	
	float TimeSinceLastRun = 0.f;

	/**
	 * Push of the last pass per unit, paid out evenly over the frames until the next pass (DeltaTime /
	 * ExecutionInterval each frame - same total). It used to go in as one kick every ExecutionInterval: a sideways jolt
	 * on a 0.1 s rhythm that swung tanks squeezing between two others left and right (05.12.2026).
	 */
	TMap<FMassEntityHandle, FVector> SpreadPush;
};
