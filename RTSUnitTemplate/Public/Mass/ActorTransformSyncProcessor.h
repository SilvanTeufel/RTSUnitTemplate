// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassCommonFragments.h" // For FTransformFragment
#include "Characters/Unit/UnitBase.h"
// Include your hypothetical FMassActorFragment or MassRepresentationFragments if using that system
#include "MassEntityQuery.h"
#include "ActorTransformSyncProcessor.generated.h"

// Forward declaration if needed
class UMassRepresentationSubsystem;

UCLASS()
class RTSUNITTEMPLATE_API UActorTransformSyncProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UActorTransformSyncProcessor();

	// Global logging toggle for this processor
	bool bShowLogs = false;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float AccumulatedTimeA = 0.0f;
	
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float AccumulatedTimeB = 0.0f;
	
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float VerticalInterpSpeed = 10.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float VerticalDeadInterpSpeed = 15.f;

	/** Flyers sink with VerticalInterpSpeed x this (rise at full speed) - see HandleGroundAndHeight. */
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float FlyerDescentSpeedFactor = 0.35f;
	
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float VisualISMActorSyncTime = 0.f;

	/**
	 * Adaptive cadence of actor synchronization: from which unit count throttling applies.
	 *
	 * WHAT FOR: DispatchPendingUpdates calls Actor->SetActorTransform every frame for every moved
	 * unit. Measured on 18.09.2026 on LevelSix with 510 units: 2.385 ms at 509 transfers,
	 * i.e. 61 % of the processor's 3.773 ms. With a 0.5 s cadence the transfers drop to 18 per
	 * frame and the item to 0.088 ms - the processor as a whole to 1.402 ms. Saving 2.37 ms
	 * of 21.1 ms frame time, a good 11 %.
	 *
	 * WHY BY UNIT COUNT AND NOT BY FRAME RATE: the cadence affects the frame rate it
	 * is supposed to control - a regulation on it oscillates (throttle at 45 fps, thus 60 fps,
	 * thus unthrottle, thus 45 again). Exactly this bug was once already in the
	 * distance brake of the client prediction. The unit count is predictive instead of reactive:
	 * throttling happens BEFORE the frame rate collapses.
	 *
	 * Below this number VisualISMActorSyncTime applies (default 0 = every frame).
	 *
	 * 21.09.2026: raised from 150 to 300 - throttling started too early and was already visible
	 * in medium-sized fights. Overridable at runtime via RTS.ActorSync.StartUnits and
	 * RTS.ActorSync.FullUnits without rebuilding.
	 */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Performance")
	int32 ActorSyncScaleStartUnits = 300;

	/** From this unit count on the full cadence ActorSyncMaxInterval applies. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Performance")
	int32 ActorSyncScaleFullUnits = 500;

	/** Largest cadence (s). Linearly interpolated in between. 0 disables the adaptation. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Performance")
	float ActorSyncMaxInterval = 0.5f;

	/** Unit count of the last pass - basis of the adaptation. */
	int32 LastFrameUnitCount = 0;

	/** Returns the currently valid cadence. See ActorSyncScaleStartUnits. */
	float CalculateActorSyncInterval() const;
	
	/** Minimum distance the unit must move for a new rotation to be computed (prevents jitter at standstill). */
	UPROPERTY(EditDefaultsOnly, Category = RTSUnitTemplate)
	float MinMovementDistanceForRotation = 1.0f;

	UPROPERTY(EditAnywhere, Category = "Performance Throttling", meta = (ClampMin = "0.001", UIMin="0.001"))
	float MinTickInterval = 0.01f; // Fastest update rate (e.g., at high FPS)
	
	UPROPERTY(EditAnywhere, Category = "Performance Throttling", meta = (ClampMin = "0.01", UIMin="0.01"))
	float MaxTickInterval = 0.5f; // Slowest update rate (e.g., at low FPS)

	// ============================================================================================
	// LUX-ANPASSUNG (28.08.2026) - rescue when a unit falls through the map.
	// Must move along when porting into the original template. See REAPPLY_AFTER_PLUGIN_SWAP.md.
	// ============================================================================================

	/**
	 * Seconds without ground under the unit after which it is reset to the last safe position.
	 * 0 = rescue off.
	 *
	 * Do not choose smaller than about 0.5: short groundless moments are normal (edge, ramp,
	 * gap between two meshes) and should NOT lead to a jump.
	 */
	// Config: UMassProcessor is UCLASS(config = Mass, defaultconfig) - with the Config specifier
	// these two values are in Config/DefaultMass.ini under
	// [/Script/RTSUnitTemplate.ActorTransformSyncProcessor] and can be changed without a rebuild,
	// just like ExecutionOrder and ProcessingPhase next to them. Without Config a change to the
	// class default does not apply: the running processor instances do not re-read it.
	UPROPERTY(config, EditAnywhere, Category = "RTSUnitTemplate|Absturz-Rettung", meta = (ClampMin = "0.0", UIMin = "0.0", UIMax = "10.0"))
	float FallRescueAfterSeconds = 1.0f;

	/**
	 * Absolute height below which the rescue happens immediately - without waiting for FallRescueAfterSeconds.
	 * Whoever is that deep does not come back on their own.
	 */
	UPROPERTY(config, EditAnywhere, Category = "RTSUnitTemplate|Absturz-Rettung")
	float FallRescueBelowZ = -3000.f;

	// FPS thresholds for interpolation range
	UPROPERTY(EditAnywhere, Category = "Performance Throttling", meta = (ClampMin = "1.0", UIMin="1.0"))
	float LowFPSThreshold = 30.0f; // Below this FPS, use MaxTickInterval
	
	UPROPERTY(EditAnywhere, Category = "Performance Throttling", meta = (ClampMin = "1.0", UIMin="1.0"))
	float HighFPSThreshold = 60.0f; // Above this FPS, use MinTickInterval
		
	
protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	//virtual void Initialize(UObject& Owner) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

private:
	FMassEntityQuery EntityQuery;

	FMassEntityQuery ClientEntityQuery;
	
	// Cache subsystem pointer for efficiency
	UPROPERTY(Transient)
	UMassRepresentationSubsystem* RepresentationSubsystem; // Example if using Representation Subsystem


	// Separated execution paths
	void ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
	void ExecuteRepClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
	void ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
	
	//----------------------------------------------------------------------//
	// HELPER FUNCTIONS for Execute()                                       //
	//----------------------------------------------------------------------//
	
	bool ShouldProceedWithTick(const float FrameDeltaTime, float& OutAccumulatedDeltaTime);
	
	void HandleGroundAndHeight(const AUnitBase* UnitBase, FMassAgentCharacteristicsFragment& CharFragment, const FVector& CurrentActorLocation, const float ActualDeltaTime, FTransform& MassTransform, FVector& InOutFinalLocation, bool bIsDead = false) const;
	
	void RotateTowardsMovement(AUnitBase* UnitBase, const FVector& CurrentVelocity, const FVector& DesiredVelocity, const FMassCombatStatsFragment& Stats, const FMassAgentCharacteristicsFragment& Char, const FMassAIStateFragment& State, const FVector& CurrentActorLocation, float ActualDeltaTime, FTransform& InOutMassTransform) const;
	
	void RotateTowardsTarget(AUnitBase* UnitBase, FMassEntityManager& EntityManager, const FMassAITargetFragment& TargetFrag, const FMassCombatStatsFragment& Stats, const FMassAgentCharacteristicsFragment& Char, const FVector& CurrentActorLocation, float ActualDeltaTime, FTransform& InOutMassTransform, bool bPreferEnemy = false) const;
	
	void DispatchPendingUpdates(TArray<FActorTransformUpdatePayload>&& PendingUpdates);

	bool RotateTowardsAbility(AUnitBase* UnitBase, const FMassAITargetFragment& TargetFrag, const FMassCombatStatsFragment& Stats, const FMassAgentCharacteristicsFragment& Char, const FVector& CurrentActorLocation, float ActualDeltaTime, FTransform& InOutMassTransform) const;


};