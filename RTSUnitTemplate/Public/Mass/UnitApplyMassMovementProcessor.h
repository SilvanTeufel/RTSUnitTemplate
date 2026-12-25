// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityQuery.h"
#include "UnitApplyMassMovementProcessor.generated.h"

// Forward declarations
struct FMassEntityManager;
struct FMassExecutionContext;

/**
 * 
 */
UCLASS()
class RTSUNITTEMPLATE_API UUnitApplyMassMovementProcessor : public UMassProcessor
{
	GENERATED_BODY()
public:
	UUnitApplyMassMovementProcessor();

	// Global logging toggle for this processor
	UPROPERTY(EditAnywhere, Category = RTSUnitTemplate)
	bool bShowLogs = false;

	UPROPERTY(EditAnywhere, Category = RTSUnitTemplate)
	float SoftAvoidanceZExtent = 5000.f;

	// --------------------------------------------------------------------------------------------
	// Deadlock resolution at obstacles.
	//
	// Measured on 29.08.2026 over 1130 observations: 98 % of the units that do not move from the spot
	// despite a set desired speed have an avoidance force pointing almost exactly against
	// their running direction (mean cosine -0.96), and with strength 275 against desired speed 450
	// it is enough to neutralise the movement. Both go into the same sum
	// (AccelInput + avoidance force), so the net is zero - the unit treads water,
	// typically in front of a building on the way to the base or to the extraction site.
	//
	// The correction leaves the STRENGTH of the avoidance force untouched - units should still
	// not run into obstacles - and only rotates its DIRECTION: the braking share is trimmed to
	// Bremsanteil and redirected sideways, so the unit walks around the obstacle
	// instead of pushing against it.
	// --------------------------------------------------------------------------------------------
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Ausweichen")
	bool bTangentialAvoidance = true;

	/** Share of the frontally braking avoidance force that is kept. 0 = do not brake at all. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Ausweichen", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float AvoidanceBrakeFactor = 0.25f;

	/** Rotates a braking avoidance force sideways. See comment above. */
	FVector RedirectedAvoidanceForce(const FVector& EvadeForce, const FVector& TargetVelocity, const FVector& ActualVelocity) const;
	
protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

private:
	FMassEntityQuery EntityQuery;

	FMassEntityQuery ClientEntityQuery;
	
	// Separated execution paths
	void ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
	void ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context);

	// --------------------------------------------------------------------------------------------
	// Stand watch (diagnostics): last known position per unit with timestamp.
	//
	// This lets you count how many units stand still longer - including those without
	// intent to move, which the blocked counter does not see. Only the server branch writes here,
	// and it runs on the GameThread (bRequiresGameThreadExecution), so without a lock.
	// --------------------------------------------------------------------------------------------
	struct FStationaryWatch
	{
		FVector BuildingLocation = FVector::ZeroVector;
		double Time = 0.0;
	};
	TMap<FMassEntityHandle, FStationaryWatch> StationaryWatches;

	// Building locations for the distance measurement of the stuck units. Gathered once a second -
	// a TActorIterator per tick would be too expensive, and the buildings do not move.
	TArray<FVector> BuildingLocations;
	double BuildingLocationsStamp = -1.0;
};
