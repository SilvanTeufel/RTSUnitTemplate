// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityTypes.h"
#include "MassCommonFragments.h"     // FTransformFragment
#include "MassEntitySubsystem.h"
#include "MassMovementFragments.h"  // FMassVelocityFragment, FMassMoveTargetFragment
#include "MassNavigationFragments.h" // FUnitNavigationPathFragment (Assumes this exists from previous step)
#include "UnitNavigationFragments.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "MassEntityQuery.h"
#include "UnitMovementProcessor.generated.h"

// Forward Declarations
class UNavigationSystemV1;
class UWorld;
struct FMassExecutionContext;

UCLASS()
class RTSUNITTEMPLATE_API UUnitMovementProcessor : public UMassProcessor
{
    GENERATED_BODY()

public:
    UUnitMovementProcessor();

protected:
    // Configuration function called during initialization.
    virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
    virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;

    // Execute is called during the processing phase and applies the logic on each entity chunk.
    virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

    UPROPERTY(EditAnywhere, Category = "Navigation")
    FVector NavMeshProjectionExtent = FVector(100.0f, 100.0f, 500.0f);

    // --------------------------------------------------------------------------------------------
    // Arrival protection in path mode.
    //
    // For the player's direct control this protection has long existed (see FMassDirectControlTag
    // further down in the cpp): at the target no further steering, otherwise the unit overshoots,
    // turns around and oscillates around the point. In path mode it was missing - there only the path
    // was reset on arrival, but the desired velocity stayed set and kept pointing
    // at the point the unit was already standing on.
    //
    // Measured on 29.08.2026: for blocked workers the desired velocity points almost exactly against the
    // travel direction (cosine -0.90) and the acceleration cancels the current movement every tick
    // completely (change 98 at speed 97).
    // --------------------------------------------------------------------------------------------
    UPROPERTY(EditAnywhere, Category = "Navigation|Ankunft")
    bool bArrivalGuardInPathMode = true;

    /**
      * The arrival radius must cover at least the distance a unit covers in ONE tick
      * - otherwise at a low frame rate it jumps over it without ever reaching
      * the point and oscillates endlessly. Measured: at 10 FPS that is about 45 units, at
      * 52 FPS still about 8. The factor gives the safety margin on this step size.
      */
    UPROPERTY(EditAnywhere, Category = "Navigation|Ankunft", meta = (ClampMin = "1.0", UIMax = "3.0"))
    float ArrivalRadiusStepFactor = 1.5f;
    
    UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
    float ExecutionInterval = 0.1f;
    
    // Counter for the diagnostics in RequestPathfindingAsync: how often a usable partial path
    // is discarded because the unit is not standing in an energy wall. Deliberately NOT static -
    // a process-lifetime counter survives the change of the PIE session and distorts the measurement.
    // Shared pointer because pathfinding runs on a background thread: the lambda captures
    // a copy of the pointer and keeps the counter alive without capturing `this`.
    TSharedPtr<FThreadSafeCounter, ESPMode::ThreadSafe> EvadeDiscardCounter;

    void RequestPathfindingAsync(FMassEntityHandle Entity, FVector StartLocation, FVector EndLocation, bool bAutoRepath = false, int32 GapPassClass = 0);
    void ResetPathfindingFlagDeferred(FMassEntityHandle Entity);

private:
    FMassEntityQuery EntityQuery;
	FMassEntityQuery ClientEntityQuery;
    
    
    UPROPERTY(EditDefaultsOnly, Category = "Movement")
    float PathWaypointAcceptanceRadius = 100.f; // Example value, adjust as needed

    /**
      * The target shift from which a NEW path is requested.
      *
      * Previously the comparison was exact (`PathTargetLocation != FinalDestination`). When chasing
      * an enemy the target moves every tick, so the comparison was practically always
      * true - a new path search every round, and while that runs the velocity is set to zero
      * ("no blind forward walking"). The unit therefore stood still permanently although
      * its MoveTarget carried full speed: measured TargetSpeed 900 at displacement 0, path never beyond two
      * points. That was the cause of "combat units running on the spot".
      *
      * 250 is deliberately generous: smaller than any sensible attack range of the ranged units
      * and large enough that a normally walking enemy does not force replanning at every step.
      */
    UPROPERTY(EditDefaultsOnly, Category = "Movement", meta=(ClampMin="0.0"))
    float PathRetargetTolerance = 250.f;

	UPROPERTY(Transient)
    TObjectPtr<UMassEntitySubsystem> EntitySubsystem;

    FSharedConstNavQueryFilter CachedStrictFilter;
    
    void ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
    void ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context);

};

