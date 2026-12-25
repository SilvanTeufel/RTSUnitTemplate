// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityTypes.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "Mass/UnitMassTag.h"
#include "MassEntityQuery.h"
#include "EnergyWallFieldProcessor.generated.h"

struct FMassExecutionContext;

/**
  * Registers the EnergyWall in the Mass world - both things the collision of the NavObstacleBox
  * should have done so far and could not.
  *
  * WHY AT ALL: units have NO collision (user requirement, set in the blueprints;
  * only the hero unit has QueryOnly). An OnComponentBeginOverlap on the NavObstacleBox
  * therefore never fires - the effect on touching the wall was never applied, and nobody
  * could stop pushing through. Overlap queries are generally not a suitable tool for
  * units in this project; the same trap already existed in CC detection.
  *
  * WHAT THIS PROCESSOR DOES, per frame (since 01.10.2026, previously every 0.05 s):
  *  1. It reads the CURRENT geometry of every active wall: the two tower centers as a
  *     segment in XY, the real half wall thickness (box X half extent) and the height from the
  *     NavObstacleBox. The box is re-measured at runtime (RegisterObstacle), so it is
  *     read and not cached.
  *  2. It measures each unit's distance to the SEGMENT (capsule around the wall). Behind a tower the
  *     nearest point clamps to the tower center, the repulsion direction becomes radial there and
  *     stays continuous. Previously the field was the padded box: it protruded 200 uu beyond each
  *     tower, the direction was the box side with the smallest penetration (sign change
  *     on the center line, jump on the diagonals), plus hard displacement by depth+10 uu. The
  *     attackers of a tower were pushed into this blade by the separation push and jumped in a
  *     sawtooth - the jitter at the pillars.
  *  3. On contact the gameplay effect is applied (friend or foe depending on TeamId), with
  *     a lockout time per unit, so not every pass triggers it again.
  *  4. In the band in front of the wall (ContactBand) the share of velocity, force and
  *     desired velocity pointing INTO the wall is proportionally removed - the unit slides
  *     along the wall. This also prevents pushing through by other units: the
  *     separation push adds up in tight formation and otherwise shoved units right through the wall.
  *     The processor therefore runs AFTER Separation, SoftAvoidance and MovingAvoidance - it sees
  *     the finished push and can take it back.
  *  5. If the unit is stuck inside anyway, a damped spring pushes it out; only what
  *     is stuck beyond HardCorrectionSlop is still displaced hard.
  *
  * With this the box's collision logic can be switched off; for the navigation mesh it
  * stays responsible unchanged (NavModifier + CanEverAffectNavigation).
  */
UCLASS()
class RTSUNITTEMPLATE_API UEnergyWallFieldProcessor : public UMassProcessor
{
	GENERATED_BODY()
public:
	UEnergyWallFieldProcessor();

	/** Draws the wall segments and repulsion directions (red = stuck inside). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	bool Debug = false;

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	/**
	  * Tick rate. 0 runs the processor every frame - and that has been the default since
	  * 01.10.2026. Spring and sliding act on force and velocity that are recreated every frame;
	  * if the processor ran only every third frame, the separation push would press into the wall
	  * unchecked in between.
	  */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float ExecutionInterval = 0.f;

	/**
	  * Margin added to the half wall thickness (box X half extent, 2.5-5 uu). The contact distance is
	  * half wall thickness + margin + unit capsule radius.
	  */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float ExtraHalfThickness = 0.f;

	/**
	  * Width of the band in front of the contact distance in which the share pointing into the wall is
	  * removed proportionally (0 at the band edge, full on contact). 0 = only on contact, hard.
	  */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float ContactBand = 40.f;

	/**
	  * Spring stiffness against penetration (force per uu). Limited per frame to the stable
	  * maximum (half the penetration per step), so a value that is too large does not
	  * overshoot.
	  */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float SpringStiffness = 200.f;

	/** Damping of outward movement while the unit is stuck inside. Also limited. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float SpringDamping = 10.f;

	/**
	  * Penetration that the spring resolves on its own. Only what is stuck beyond that is
	  * displaced hard (and only by this rest) - the emergency, not the normal case.
	  */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float HardCorrectionSlop = 15.f;

	/** Distance before the contact distance from which the gameplay effect counts as a touch. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float EffectContactMargin = 10.f;

	/**
	  * Below this distance to the segment the geometry no longer gives a direction; then
	  * the velocity decides (the side the unit came from), otherwise the positive
	  * perpendicular.
	  */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float NormalEpsilon = 0.5f;

	/**
	  * Also steer the desired velocity along the wall. Without this the unit keeps walking
	  * into it, and UnitApplyMassMovementProcessor redirects the counter spring (against the move
	  * direction) sideways - the unit then slips sideways instead of stopping.
	  */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	bool bSlideDesiredVelocity = true;

	/** Lockout time per unit and wall before the gameplay effect is applied again. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float EffectReapplyInterval = 1.0f;

private:
	FMassEntityQuery EntityQuery;

	float TimeSinceLastRun = 0.f;

	/** Last application time per unit and wall, for EffectReapplyInterval. */
	TMap<TPair<FMassEntityHandle, TWeakObjectPtr<AActor>>, double> LastEffectTime;
};
